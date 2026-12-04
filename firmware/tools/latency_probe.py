#!/usr/bin/env python3
"""latency_probe.py - measure how quickly the drive answers Greaseweazle commands over USB.

What it measures
  The time from sending a Greaseweazle command on the native USB port (the drive's CDC port) to
  the last byte of the reply, for each command type, while the probe (and anything else you run
  at the same time, such as web traffic) loads the drive.

Why
  FloppyBridge, the emulators' Greaseweazle driver, gives up on a reply after about 2.2 s, and its
  flux-stream reader gives up after ~150 ms of silence. When that happens the host and the drive
  fall out of step and the Amiga sees disk errors. Anything that competes with the protocol task
  (Wi-Fi, the web server, storage) must leave plenty of margin, so every firmware change that adds
  work is checked with this probe: the worst reply must stay below --limit-ms (default 250 ms).

What counts towards the limit ("reply" figures)
  - every command's full reply time, except Seek and ReadFlux;
  - Seek.overhead: the Seek reply time minus the emulated step delays (steps x step_delay), because
    the drive deliberately waits step_delay per cylinder, as a real drive does;
  - ReadFlux.ack: the time to the ReadFlux acknowledgement;
  - ReadFlux.gap: the longest silence inside a flux stream.
  ReadFlux and Seek full times are reported too. Any 2.2 s timeout is a failure.

Packet-loss regression
  Issue #1 is resolved for the default 63-byte USB payload mode; see docs/usb-packet-loss.md.
  Firmware 0.52 retains a saved UART override, `usb packet 64`, for other hosts. Record
  `get usb.packet` before changing it for diagnostics and restore the selection afterwards.
  Full-64 can still reproduce the Windows receive-cancellation loss. This probe checks flux;
  usb_check.ps1 independently checks seeded SourceBytes and delayed-reader behaviour too.

Modes
  ping   loop GetInfo(0)
  read   SetBusType(IBM-PC), Select 0, Motor 0 on, then loop Seek (random cylinder 0-79),
         Head (random), ReadFlux of 2 revolutions (12-byte form, as FloppyBridge sends it),
         GetFluxStatus. Needs a disk in the drive.
  mixed  alternate the two

Framing follows the Greaseweazle host tools (greaseweazle/usb.py, Unlicense): requests are
[cmd, len, args...] with len counting every byte; replies are [cmd, ack] plus any payload; a flux
stream ends with a 0x00 byte. On open the probe sends the 10000-baud "clear comms" sequence exactly
as usb.py does. The port's timeouts are set once, at open, as FloppyBridge and gw do: on Windows,
pyserial turns every change of `timeout` into SetCommState, which sends SET_LINE_CODING and
SET_CONTROL_LINE_STATE to the drive. The emulator must be closed: it holds the port.

Usage (Python 3.13 venv with pyserial):
  py -V:3.13 -m venv .venv && .venv\\Scripts\\pip install pyserial
  .venv\\Scripts\\python tools/latency_probe.py --port COM24 --mode mixed --seconds 60 --json l1.json
Exit code: 0 pass, 1 worst reply over the limit (or a timeout), 2 setup/protocol error.
"""

import argparse
import json
import math
import os
import random
import struct
import sys
import time

import serial
import serial.tools.list_ports

GW_VID, GW_PID = 0x1209, 0x4D69
TIMEOUT_S = 2.2  # FloppyBridge's reply timeout

# Command codes (greaseweazle/usb.py Cmd)
GET_INFO, SEEK, HEAD, SET_PARAMS, GET_PARAMS, MOTOR = 0, 2, 3, 4, 5, 6
READ_FLUX, GET_FLUX_STATUS, SELECT, SET_BUS_TYPE, RESET = 7, 9, 12, 14, 16
NAMES = {GET_INFO: "GetInfo", SEEK: "Seek", HEAD: "Head", MOTOR: "Motor",
         READ_FLUX: "ReadFlux", GET_FLUX_STATUS: "GetFluxStatus", SELECT: "Select",
         SET_BUS_TYPE: "SetBusType", SET_PARAMS: "SetParams", GET_PARAMS: "GetParams",
         RESET: "Reset"}
ACKS = {0: "Okay", 1: "Bad Command", 2: "No Index", 3: "Track 0 not found", 4: "Flux Overflow",
        5: "Flux Underflow", 6: "Write Protected", 7: "No Unit", 8: "No Bus", 9: "Bad Unit",
        10: "Bad Pin", 11: "Bad Cylinder"}
BUS_IBMPC = 1
FB_STEP_DELAY_US = 3000  # FloppyBridge's step delay
FB_MOTOR_DELAY_MS = 10   # FloppyBridge times spin-up itself


class Timeout(Exception):
    pass


class ProtocolError(Exception):
    pass


class Probe:
    def __init__(self, port, dump_dir=None):
        self.ser = serial.Serial(port, 9600, timeout=TIMEOUT_S, write_timeout=TIMEOUT_S)
        self.dump_dir = dump_dir  # corrupt streams are saved here, for analysis
        self.samples = {}  # name -> list of seconds
        self.timeouts = 0
        self.errors = []
        self.step_delay_us = 10000
        self.cyl = 0

    # -- low level -------------------------------------------------------------------------
    def clear_comms(self):
        """Greaseweazle's comms reset, exactly as usb.py Unit.reset()."""
        s = self.ser
        s.reset_output_buffer()
        s.baudrate = 10000
        s.baudrate = 9600
        s.reset_input_buffer()
        s.close()
        s.open()

    def _read_exact(self, n, deadline):
        buf = bytearray()
        while len(buf) < n:
            chunk = self.ser.read(n - len(buf))  # waits up to TIMEOUT_S
            if not chunk or (len(buf) + len(chunk) < n and time.perf_counter() > deadline):
                raise Timeout()
            buf += chunk
        return bytes(buf)

    def command(self, req, payload=0, allow=(0,)):
        """Send one request; return (ack, payload bytes, seconds from send to the last byte)."""
        t0 = time.perf_counter()
        name = NAMES.get(req[0], req[0])
        self.ser.write(req)
        deadline = t0 + TIMEOUT_S
        try:
            c, ack = self._read_exact(2, deadline)
            if c != req[0]:
                raise ProtocolError(f"{name}: reply for command {c}")
            data = self._read_exact(payload, deadline) if ack == 0 and payload else b""
        except Timeout:
            raise Timeout(f"{name}: no reply within {TIMEOUT_S} s") from None
        dt = time.perf_counter() - t0
        if ack not in allow:
            raise ProtocolError(f"{NAMES.get(req[0], req[0])}: {ACKS.get(ack, ack)}")
        return ack, data, dt

    def record(self, name, seconds):
        self.samples.setdefault(name, []).append(seconds)

    def timed(self, name, req, payload=0):
        try:
            _, data, dt = self.command(req, payload)
        except Timeout as e:
            self.timeouts += 1
            self.errors.append(f"{self.elapsed()}: {e}")
            self.resync()
            return None
        self.record(name, dt)
        return data

    def stalled(self, cyl, head, n, at):
        """A flux stream went silent for TIMEOUT_S: FloppyBridge would have given up. Wait a
        while longer to tell a long stall from a drive that has stopped sending."""
        self.timeouts += 1
        msg = f"{self.elapsed()}: ReadFlux: stream silent for {TIMEOUT_S} s after {n} bytes, " \
              f"{at:.2f} s into the read (cyl {cyl} head {head})"
        t1 = time.perf_counter()
        more = b""
        while not more and time.perf_counter() - t1 < 10.0:
            more = self.ser.read(1)
        if more:
            msg += f"; resumed after {time.perf_counter() - t1 + TIMEOUT_S:.1f} s"
            self.drain()
            self.errors.append(msg)
            self.command(struct.pack("2B", GET_FLUX_STATUS, 2), allow=range(256))
            return
        self.errors.append(msg + "; nothing more within 12 s")
        raise Timeout(msg + "; the drive stopped sending")

    def elapsed(self):
        return f"{time.perf_counter() - getattr(self, 'start', time.perf_counter()):.1f} s"

    def drain(self):
        """Read and discard whatever the drive is still sending."""
        while self.ser.in_waiting or self.ser.read(1):
            self.ser.read(self.ser.in_waiting)

    def resync(self):
        """After a timeout the link may be out of step: reset it as gw does."""
        self.clear_comms()

    # -- setup -----------------------------------------------------------------------------
    def open(self):
        self.clear_comms()
        _, info, _ = self.command(struct.pack("3B", GET_INFO, 3, 0), 32)
        major, minor, _main_fw, _max_cmd, self.sample_freq, hw_model, hw_sub, _usb_speed, \
            _mcu_id = struct.unpack("<4BI4B", info[:12])
        self.identity = f"Greaseweazle firmware {major}.{minor}, model {hw_model}.{hw_sub}, " \
                        f"{self.sample_freq / 1e6:g} MHz"

    def setup_drive(self):
        """FloppyBridge's open sequence, then spin the motor up."""
        self.command(struct.pack("2B", RESET, 2))
        _, d, _ = self.command(struct.pack("4B", GET_PARAMS, 4, 0, 10), 10)
        delays = list(struct.unpack("<5H", d))  # select, step, settle, motor, watchdog
        delays[1], delays[3] = FB_STEP_DELAY_US, FB_MOTOR_DELAY_MS
        self.step_delay_us = delays[1]
        self.command(struct.pack("<3B5H", SET_PARAMS, 13, 0, *delays))
        self.command(struct.pack("3B", SET_BUS_TYPE, 3, BUS_IBMPC))
        self.command(struct.pack("3B", SELECT, 3, 0))
        self.command(struct.pack("4B", MOTOR, 4, 0, 1))
        self.command(struct.pack("2Bb", SEEK, 3, 0))  # recalibrate, as FB's findTrack0
        self.cyl = 0
        self.drive_ready = True

    # -- iterations ------------------------------------------------------------------------
    def ping(self):
        self.timed("GetInfo", struct.pack("3B", GET_INFO, 3, 0), 32)

    def read_track(self):
        cyl, head = random.randrange(80), random.randrange(2)
        steps = abs(cyl - self.cyl)
        t0 = time.perf_counter()
        if self.timed("Seek", struct.pack("2Bb", SEEK, 3, cyl)) is None:
            return
        self.cyl = cyl
        self.record("Seek.overhead",
                    max(0.0, time.perf_counter() - t0 - steps * self.step_delay_us / 1e6))
        if self.timed("Head", struct.pack("3B", HEAD, 3, head)) is None:
            return
        # 12-byte form: ticks 0, max_index 3 (two full revolutions, as usb.py's revs+1), linger.
        linger = int(self.sample_freq * 500e-6)
        req = struct.pack("<2BIHI", READ_FLUX, 12, 0, 3, linger)
        t0 = time.perf_counter()
        try:
            self.ser.write(req)
            c, ack = self._read_exact(2, t0 + TIMEOUT_S)
            t_ack = time.perf_counter()
            if c != READ_FLUX or ack != 0:
                raise ProtocolError(f"ReadFlux: {ACKS.get(ack, ack)}")
        except Timeout:
            self.timeouts += 1
            self.errors.append(f"{self.elapsed()}: ReadFlux: no ACK within {TIMEOUT_S} s (cyl {cyl} head {head})")
            self.resync()
            self.setup_drive()
            return
        n, last, gap = 0, t_ack, 0.0
        stream = bytearray()
        while True:
            chunk = self.ser.read(max(1, self.ser.in_waiting))
            now = time.perf_counter()
            if not chunk:
                self.stalled(cyl, head, n, now - t0)
                return
            gap, last, n = max(gap, now - last), now, n + len(chunk)
            stream += chunk
            if chunk[-1] == 0:
                break
        bad = check_revolutions(stream, self.sample_freq)
        if bad:
            self.errors.append(f"{self.elapsed()}: ReadFlux cyl {cyl} head {head}: {bad}")
            self.corrupt = getattr(self, "corrupt", 0) + 1
            if self.dump_dir:
                os.makedirs(self.dump_dir, exist_ok=True)
                name = f"corrupt{self.corrupt:03d}_c{cyl}h{head}.bin"
                with open(os.path.join(self.dump_dir, name), "wb") as f:
                    f.write(stream)
        self.record("ReadFlux", last - t0)
        self.record("ReadFlux.ack", t_ack - t0)
        self.record("ReadFlux.gap", gap)
        self.flux_bytes = getattr(self, "flux_bytes", 0) + n
        st = self.timed("GetFluxStatus", struct.pack("2B", GET_FLUX_STATUS, 2))
        # timed() raises ProtocolError on a non-zero status, e.g. No Index with no disk.
        return st


def check_revolutions(dat, sample_freq):
    """Integrity check of a flux stream (Greaseweazle encoding, as usb.py decodes it). The drive's
    disk turns at exactly 300 rpm, so consecutive index pulses must be exactly one revolution
    (200 ms) apart. A packet lost or repeated on the way shifts that. Returns a problem or None."""
    rev = round(sample_freq * 0.2)
    ticks, index, i, end = 0, [], 0, len(dat) - 1

    def n28(j):
        return (((dat[j] & 254) >> 1) + ((dat[j + 1] & 254) << 6) +
                ((dat[j + 2] & 254) << 13) + ((dat[j + 3] & 254) << 20))
    try:
        while i < end:
            b = dat[i]
            if b == 255:
                op = dat[i + 1]
                if op == 1:
                    index.append(ticks + n28(i + 2))
                elif op == 2:
                    ticks += n28(i + 2)
                elif op != 3:
                    return f"bad opcode {op} at byte {i}"
                i += 6
            elif b < 250:
                ticks += b
                i += 1
            else:
                ticks += 250 + (b - 250) * 255 + dat[i + 1] - 1
                i += 2
    except IndexError:
        return "stream ends inside an encoded value"
    for a, b in zip(index, index[1:]):
        if b - a != rev:
            return f"revolution of {b - a} ticks, not {rev}"
    return None


def summarise(samples):
    out = {}
    for name, xs in sorted(samples.items()):
        s = sorted(xs)

        def pick(q):  # nearest-rank percentile
            return s[min(len(s) - 1, max(0, math.ceil(q * len(s)) - 1))]
        out[name] = {"count": len(s), "mean_ms": 1000 * sum(s) / len(s), "p50_ms": 1000 * pick(0.5),
                     "p99_ms": 1000 * pick(0.99), "max_ms": 1000 * s[-1]}
    return out


# Full times that include deliberate delays or stream transfer, so they don't count to the limit.
NOT_REPLY = {"Seek", "ReadFlux"}


def find_port():
    for p in serial.tools.list_ports.comports():
        if p.vid == GW_VID and p.pid == GW_PID:
            return p.device
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="the drive's native USB port (default: find 1209:4D69)")
    ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--mode", choices=("ping", "read", "mixed"), default="mixed")
    ap.add_argument("--limit-ms", type=float, default=250)
    ap.add_argument("--json", metavar="FILE", help="also write the results as JSON")
    ap.add_argument("--samples", action="store_true",
                    help="with --json, also write every time measured (ms), per command in order")
    ap.add_argument("--dump", metavar="DIR", help="save each corrupt flux stream in DIR")
    ap.add_argument("--progress", type=float, default=0, metavar="SECONDS",
                    help="print periodic integrity totals (0 disables progress)")
    ap.add_argument("--stop-on-error", action="store_true",
                    help="end the soak after the first timeout or corrupt stream")
    args = ap.parse_args()
    if args.progress < 0:
        ap.error("--progress must be non-negative")

    port = args.port or find_port()
    if not port:
        print("No Greaseweazle (1209:4D69) found; give --port. Is the emulator holding it?")
        return 2
    fatal = None
    try:
        probe = Probe(port, args.dump)
        probe.open()
        if args.mode != "ping":
            probe.setup_drive()
        print(f"{port}: {probe.identity}; mode {args.mode} for {args.seconds:g} s")
        end = time.perf_counter() + args.seconds
        probe.start = time.perf_counter()
        next_report = probe.start + args.progress
        i = 0
        try:
            while time.perf_counter() < end:
                if args.mode == "ping" or (args.mode == "mixed" and i % 2 == 0):
                    probe.ping()
                else:
                    probe.read_track()
                i += 1
                if args.stop_on_error and (probe.timeouts or getattr(probe, "corrupt", 0)):
                    break
                if args.progress and time.perf_counter() >= next_report:
                    print(f"{probe.elapsed()}: {len(probe.samples.get('ReadFlux', []))} reads, "
                          f"{getattr(probe, 'flux_bytes', 0) / 1e6:.1f} MB, "
                          f"{probe.timeouts} timeouts, {getattr(probe, 'corrupt', 0)} corrupt", flush=True)
                    next_report = time.perf_counter() + args.progress
        except KeyboardInterrupt:
            # Let a flux stream in progress finish before closing the port, so the drive is
            # left waiting for a command rather than halfway through a transfer.
            print("stopped early")
            probe.drain()
        except (ProtocolError, Timeout, serial.SerialException) as e:
            fatal = f"{probe.elapsed()}: {e or 'no reply'}"
    except (ProtocolError, Timeout, serial.SerialException) as e:
        print(f"error: {e or 'no reply'}" + ("  (is a disk inserted?)" if "No Index" in str(e) else ""))
        return 2

    stats = summarise(probe.samples)
    actual_seconds = time.perf_counter() - probe.start
    reply = [v["max_ms"] for k, v in stats.items() if k not in NOT_REPLY]
    worst = max(reply) if reply else 0.0
    ok = probe.timeouts == 0 and worst < args.limit_ms and not fatal and not getattr(probe, "corrupt", 0)

    print(f"\n{'command':<16}{'count':>7}{'mean':>9}{'p50':>9}{'p99':>9}{'max':>9}   (ms)")
    for k, v in stats.items():
        mark = "" if k not in NOT_REPLY else "   (full time, not a reply figure)"
        print(f"{k:<16}{v['count']:>7}{v['mean_ms']:>9.1f}{v['p50_ms']:>9.1f}"
              f"{v['p99_ms']:>9.1f}{v['max_ms']:>9.1f}{mark}")
    if getattr(probe, "flux_bytes", 0):
        n = stats["ReadFlux"]["count"]
        print(f"flux streamed: {probe.flux_bytes / 1e6:.1f} MB, {probe.flux_bytes / n / 1e3:.0f} KB per read")
    print(f"timeouts: {probe.timeouts}   corrupt streams: {getattr(probe, 'corrupt', 0)}")
    for e in probe.errors[:10]:
        print(f"  {e}")
    if fatal:
        print(f"stopped by an error at {fatal}")
    print(f"worst reply: {worst:.1f} ms (limit {args.limit_ms:g} ms) -> {'PASS' if ok else 'FAIL'}")

    if args.json:
        with open(args.json, "w") as f:
            json.dump({"port": port, "identity": probe.identity, "mode": args.mode,
                       "seconds": args.seconds, "limit_ms": args.limit_ms, "stats": stats,
                       "actual_seconds": actual_seconds, "flux_bytes": getattr(probe, "flux_bytes", 0),
                       "timeouts": probe.timeouts, "corrupt": getattr(probe, "corrupt", 0),
                       "errors": probe.errors,
                       "worst_reply_ms": worst, "fatal": fatal, "pass": ok,
                       **({"samples_ms": {k: [round(1000 * x, 2) for x in v]
                                          for k, v in probe.samples.items()}} if args.samples else {})},
                      f, indent=2)
    return 2 if fatal else 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
