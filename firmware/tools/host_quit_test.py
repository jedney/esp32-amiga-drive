#!/usr/bin/env python3
"""host_quit_test.py - an emulator quits in the middle of a read or a write; does the next session
start clean? (TEST_PLAN T12)

FloppyBridge never sends Greaseweazle's "clear comms" when it opens the port. So if an emulator
quits (or crashes) while the drive is streaming a ReadFlux, or while it is receiving a WriteFlux,
the next session would meet the rest of the old stream, or have its first command swallowed as
flux. The drive's host-stall timeout (3 s, protocol doc section 6) drops what the departed host
never took. This script plays both cases like FloppyBridge (9600 baud, no clear comms), waits,
opens the port again and checks that GetInfo gets exactly its 34-byte reply.

Usage (Python with pyserial; emulator closed; a disk inserted, e.g. `insert savetest`):
  python tools/host_quit_test.py [--port COMx] [--wait 4]
Exit code 0 if both cases are clean.
"""

import argparse
import struct
import sys
import time

import serial
import serial.tools.list_ports


def find_port():
    for p in serial.tools.list_ports.comports():
        if p.vid == 0x1209 and p.pid == 0x4D69:
            return p.device
    return None


def cmd(s, req, payload=0):
    s.write(req)
    r = s.read(2 + payload)
    if len(r) < 2 or r[0] != req[0] or r[1] != 0:
        raise RuntimeError(f"command {req[0]}: reply {r[:2].hex()}")
    return r


def session_quits(port, mode):
    s = serial.Serial(port, 9600, timeout=2.2)
    s.reset_input_buffer()
    cmd(s, bytes([0, 3, 0]), 32)        # GetInfo
    cmd(s, bytes([14, 3, 1]))           # SetBusType IBM-PC
    cmd(s, bytes([12, 3, 0]))           # Select 0
    cmd(s, bytes([6, 4, 0, 1]))         # Motor on
    cmd(s, struct.pack("2Bb", 2, 3, 40))  # Seek 40
    if mode == "read":
        s.write(struct.pack("<2BIHI", 7, 12, 0, 3, 12000))  # ReadFlux, ~2.5 revolutions
        s.read(2000)                                        # take a little, then "crash"
    else:
        cmd(s, bytes([8, 4, 1, 0]))                         # WriteFlux
        s.write(bytes([96, 144, 96, 192] * 2000))           # part of the flux, no terminator
    s.close()


def next_session_clean(port):
    s = serial.Serial(port, 9600, timeout=2.2)
    s.reset_input_buffer()
    s.write(bytes([0, 3, 0]))
    r = s.read(34)
    time.sleep(0.2)
    extra = s.read(s.in_waiting)
    s.close()
    return len(r) == 34 and r[:2] == b"\x00\x00" and not extra, len(r), len(extra)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--port")
    ap.add_argument("--wait", type=float, default=4.0, help="seconds before reopening (> 3)")
    args = ap.parse_args()
    port = args.port or find_port()
    if not port:
        print("No Greaseweazle (1209:4D69) found; is the emulator holding the port?")
        return 2
    ok = True
    for mode in ("read", "write"):
        session_quits(port, mode)
        time.sleep(args.wait)
        clean, n, extra = next_session_clean(port)
        print(f"quit mid-{mode}, reopened after {args.wait:g} s: GetInfo {n} bytes, "
              f"{extra} stale bytes -> {'CLEAN' if clean else 'NOT CLEAN'}")
        ok &= clean
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
