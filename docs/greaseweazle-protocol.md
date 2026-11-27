# Greaseweazle protocol, as used by FloppyBridge and the `gw` tools

How the drive's Greaseweazle emulation was derived, and the decisions it follows (§6). Written 22–23 Nov 2026 from the reference sources in `reference/` (git-ignored) and checked on hardware. [DESIGN.md](DESIGN.md) describes the firmware as built.

| Source | Version read | Licence | How it is used here |
|---|---|---|---|
| `keirf/greaseweazle` `src/greaseweazle/usb.py`, `tools/*.py` | master, Nov 2026 | Unlicense | Host-side command and flux format. Fine to follow closely. |
| `keirf/greaseweazle-firmware` `inc/cdc_acm_protocol.h`, `src/floppy.c`, `src/usb/cdc_acm.c` | v1.8 | Unlicense | Device semantics: pins, NoClickStep, termination rules, defaults. |
| `RobSmithDev/FloppyDriveBridge` `floppybridge/GreaseWeazle*.cpp`, `CommonBridgeTemplate.cpp` | 1.6.x master | MPL-2.0 / GPL-2.0+ | **Behaviour only.** Nothing below is copied from it; it describes what the plugin sends and expects. |
| `adafruit/Adafruit_Floppy` `examples/greaseweazle` | master | MIT | Worked example of a non-Greaseweazle board passing as one. |

"FB" below means FloppyBridge's Greaseweazle driver. "GW" means the real Greaseweazle firmware. "`gw`" means the Python host tools.

---

## 1. How the hosts find and use the device

### 1.1 How FB decides whether DISKCHANGE is supported
- **It probes; it never looks at `hw_model`, `hw_submodel` or the firmware version.**
- After `SetBusType`, FB sends `GetPin(28)` and then `GetPin(34)` (it calls this `checkPins()`).
  - If `GetPin(34)` returns `Okay` plus a level byte, FB sets "disk change available".
  - From then on, pin 34 is the only thing FB uses to decide whether a disk is in the drive.
- **The probe only happens on the IBM-PC bus**, i.e. FB drive selection **A** or **B**. With Shugart (DS0–DS3), FB hard-codes "no disk change" and falls back to simulated detection (periodic `ReadFlux` with `max_index=2`, looking for `NoIndex`). **Users must select IBM PC Drive A.**
- **`GetPin(28)` must succeed.** If it fails, FB reports "firmware too old" and refuses to open.
- **Polarity, as FB reads it:**

  | Pin | Level 1 | Level 0 |
  |---|---|---|
  | 34 DSKCHG | disk present and change latch clear (FB: `diskInDrive = (level == 1)`) | change latched or no disk |
  | 28 WRPROT | writable | write-protected (FB: `writeProtected = (level == 0)`) |
  | 26 TRK0 (used by `gw`) | not at cylinder 0 | at cylinder 0 (`gw`: `trk0 = not get_pin(26)`) |

- In real GW firmware, pin 34 is only readable on some boards: F7 v3 / Lightning Plus / Slim, V4 / AT32F4, and some F1 variants. Other boards return `BadPin`, which is why FB probes. **We don't have to claim a real model to get DSKCHG.** Answering `GetPin(34)` is enough.

### 1.2 Minimum firmware version, and `sample_freq`
- **FB:** refuses `major == 0 && minor < 27`, and refuses `is_main_firmware == 0` (update mode). Nothing else is version-gated.
- **`gw` tools:** need ≥ 0.31 (`EARLIEST_SUPPORTED_FIRMWARE`). `gw info` also fetches the latest release tag from GitHub and prints "New firmware version … available" if ours is lower. That message is harmless: `gw update` would fail cleanly with `BadCommand` on `SwitchFwMode`.
- **`sample_freq` is honoured everywhere.**
  - FB converts every interval with `ticks × 1e9 / sample_freq` (read) and `ns × sample_freq / 1e9` (write).
  - `gw` uses it for all flux maths.
  - Adafruit's RP2040 build reports **24 MHz**, so there is precedent.
- **Recommendation: 24,000,000.**
  - One DD cell (2 µs) is exactly 48 ticks, so 4 / 6 / 8 µs = 96 / 144 / 192 ticks. Every DD interval fits in one byte.
  - FB's longest write interval is a 5-cell run (10 µs) plus 140 ns precompensation ≈ 243 ticks, so it still fits in one byte.
  - Real GW uses 72 MHz; that would push 4 µs+ intervals into the 2-byte form.

### 1.3 How the COM port is located
- **FB:** the user either picks a COM port by hand or ticks "auto-detect". Auto-detect scores every serial port and takes the highest score above 0:

  | Match | Score |
  |---|---|
  | VID:PID `1209:4D69` (GW's own) | +20 |
  | VID:PID `1209:0001` (old shared test PID) | +10 |
  | USB product name exactly `Greaseweazle` | +10 |
  | Windows device instance ID contains `\GW` (a serial number starting `GW`, on a non-composite device) | +10 |
  | macOS port name contains `.usbmodem` | +10 |

  - With any other VID/PID, auto-detect only works on macOS (and only if ours is the only usbmodem port); on Windows and Linux the user would have to pick the COM port. Hence GW's VID:PID (§6).
  - The drive enumerates like a real Greaseweazle: one non-composite CDC-ACM device (class 2, no IAD). On Windows its instance ID is therefore `USB\VID_1209&PID_4D69\GW…`, so FB's `\GW` rule scores as well. (Up to firmware 0.1 the TinyUSB-based drive used an IAD composite descriptor, whose `MI_00` child instance ID didn't contain the serial number.)
- **`gw` tools:** `--device COMx` always works. Auto-detect (`find_port`) scores:

  | Match | Score |
  |---|---|
  | manufacturer "Keir Fraser" + product "Greaseweazle", or VID:PID `1209:4D69` | 20 |
  | **product string containing `gw-compat` (case-insensitive)** | 19 |
  | VID:PID `1209:0001` | 10 |

  - A serial number starting `GW` raises any non-zero score to 20.
  - Our VID:PID and `GW` serial already score 20, so `gw` finds the drive without `--device`.

### 1.4 Revolutions per read
FB never asks for "N revolutions". It asks for a **time window** or for **"until index k, then linger"**. The window is 259 ms: 210 ms for one revolution at the slowest allowed speed, plus 49.15 ms (1024 × 6 × 8 µs) of overlap so the revolution can be matched.

| Who / when | `ticks` | `max_index` | `max_index_linger` | Effective length |
|---|---|---|---|---|
| FB, normal track read once rotation speed is learnt (Normal/Turbo) | 259.2 ms | 0 | 0 | ≈ 1.3 rev from a random point, no index needed |
| FB, index-aligned read (Compatible, Stalling, first track, speed not yet learnt) | 0 | 1 | 259.2 ms | random start → first index → 259 ms more: ≈ 1.3–2.3 rev |
| FB "linear" read (direct/stalling helper) | 220 ms | 0 | 0 | ≈ 1.1 rev |
| FB density probe on disk insert (`checkDiskCapacity`) | 0 | 1 | 50 ns (≈ 1 tick) | random start → first index |
| FB without DSKCHG (not our case) | 0 | 2 | 0 | until 2nd index |
| `gw read`, RPM measurement (once) | 0 | 3 | 500 µs (default) | ≥ 2 full revs |
| `gw read --format amiga.amigados` per track (`default_revs = 1.1`) | 1.1 × measured rev | 3 | 500 µs | ≈ 1.1 rev |

- While the emulated motor is on, **FB streams back-to-back**: as soon as one `ReadFlux` ends it issues the next, re-reading the current track or pre-caching the other head.
- FB extracts a revolution either between two index pulses or by matching the bitstream with itself one revolution later. **Every synthetic revolution must be bit-identical, and the index must sit at the same bit position every time.** A random *start* point is fine.
- At 24 MHz an Amiga DD revolution is about 37–50 KB of stream (≈ 36 k transitions for random data; up to 50 k for zero-filled sectors and `0xAAAA` gap). The longest FB request (≈ 2.3 rev) is about 115 KB. At a realistic 0.7–1 MB/s over USB Full Speed, that's 120–160 ms, well inside the 460 ms the real drive would take.

### 1.5 Choosing `GetInfo` so FB uses real DISKCHANGE
- No hardware model needs to be faked. DSKCHG is enabled by answering `GetPin(34)` on the IBM-PC bus.
- Under the fidelity policy (§6) we still report a real DSKCHG-capable model. Values are in §3.1.

### 1.6 Amiberry (target platform, possibly locked down)
Read from `BlitterStudio/amiberry` (GPL, read-only, cloned into `reference/amiberry`).
- **It bundles its own copy of FloppyBridge** (`external/floppybridge/src`). It matches upstream 1.6.x apart from portability edits (`default:` cases, Haiku/FreeBSD includes, string conversion). **All of §2.1 applies unchanged.**
- **How the FB profile is built.** Amiberry generates four profiles (Normal, Compatible, Turbo, Stalling) from a few preferences:
  - `drawbridge_driver`: 0 = DrawBridge, 1 = Greaseweazle, 2 = SuperCard Pro
  - `drawbridge_serial_autodetect`: **default on**
  - `drawbridge_serial_port`: empty → `/dev/ttyUSB0`
  - `drawbridge_drive_cable`: **default 0 = Drive A (IBM PC)**; it offers A, B and DS0–3
  - density: **always Auto**.
- **So a locked-down Amiberry will most likely:**
  - auto-detect the port
  - use **cable A** (IBM PC, DSKCHG used), though B or DS0–3 are possible
  - run the density probe on every insert.
- **How auto-detect works on Linux** (FB `SerialIO`): it walks `/sys/class/tty/*` entries whose device path contains `usb`, and reads `idVendor`, `idProduct`, `product` and `serial` from the parent USB device. Scoring is as in §1.3:
  - The Windows `\GW` instance-ID rule can never match on Linux (the "instance ID" is just the serial number).
  - **A product string of exactly `Greaseweazle` scores +10, enough on its own.** A matching VID:PID scores 20.
- **macOS:** only `/dev/tty.usb*` ports are listed, VID/PID aren't read, and `.usbmodem` in the name scores +10. Our CDC port matches.
- **Windows** (WinUAE): the product name comes from `BusReportedDeviceDesc`. On a non-composite device, which ours is (like a real Greaseweazle), that is the product string `Greaseweazle`. (On a composite IAD device it would be the interface string.)

---

## 2. Command sequences actually sent

All requests are `[cmd, len, args…]`, where `len` counts every byte including itself. The device replies `[cmd, ack]` plus any payload. Commands are **never pipelined**: the host waits for the complete reply.

### 2.1 FloppyBridge
Serial port opened at 9600 baud, buffers purged. **No** `ClearComms` baud trick, no DTR/RTS reliance.

**Open (`openPort` + `openInterface`):**
1. `GetInfo(0)` `[00 03 00]` → 32 bytes. If the reply fails, purge and retry once. Checks: version ≥ 0.27, `is_main_firmware`.
2. `Reset` `[10 02]`.
3. `GetParams(Delays, 10)` `[05 04 00 0A]` → 10 bytes: `select_delay, step_delay, seek_settle, motor_delay, watchdog` (u16 each).
4. `SetBusType(IBMPC)` `[0E 03 01]`. For DS0–3 this would be Shugart (2).
5. `checkPins`: `Select(0)`, `GetPin(28)`, `GetPin(34)`, `Deselect`.
6. `findTrack0`:
   - `SetParams(Delays, 10 bytes)` `[04 0D 00 …]` with `step_delay = 3000 µs`
   - `Select(0)`, `Seek(0)` `[02 03 00]`, `Deselect`
   - `checkPins` again
   - `NoTrk0` on `Seek` fails the open with "Failed to find track 0".

**Main loop:**
- **Motor:**
  - `SetParams` with `motor_delay = 10 ms` (FB times spin-up itself), then `Motor(0, on)` `[06 04 00 01]`, then `Select(0)`.
  - While on, FB re-sends `Motor(0,1)` every `watchdog/2` ms, because real GW stops the motor after `watchdog` ms with no commands.
  - Off: `Motor(0, 0)`.
- **Seek:** `Seek(cyl)` with an int8 cylinder, 0–81. Then `GetPin(28)` and `GetPin(34)` unless a read is in progress.
- **Head:** `Head(0|1)` `[03 03 h]`.
- **Read:** `ReadFlux` with the **12-byte form** `[07 0C ticks:u32 max_index:u16 linger:u32]`.
  - FB reads the stream until it sees a `0x00` byte, then sends `GetFluxStatus` `[09 02]`.
  - `NoIndex` → FB marks the drive empty. `FluxOverflow` → retry.
- **Write:** `WriteFlux` with the **4-byte form** `[08 04 cue_at_index 00]` (`terminate_at_index` is always 0).
  - On `Okay` it sends the whole flux stream ending in `0x00`, reads **1 status byte**, then sends `GetFluxStatus`.
  - `Wrprot` in either the ACK or the status → FB marks the disk write-protected.
- **Disk-change poll:** only while no emulator request is queued.
  - Interval: every **500 ms** with a disk in, **3000 ms** with none. At cylinder 0 in "direct mode" it's 250 ms either way.
  - `GetPin(28)` and `GetPin(34)`.
  - If pin 34 = 0 (changed or empty), FB tries to clear the latch:
    - at cylinder 0: `NoClickStep` `[16 02]`
    - otherwise: `Seek(cyl±1)` then `Seek(cyl)`.
  - Then it reads `GetPin(34)` again. The result is FB's `diskInDrive`.
- **Emulated Amiga steps "to −1" at cylinder 0** (trackdisk's empty-drive check) → `NoClickStep`.
- **New disk seen with density = Auto:**
  - `Seek(0)`, `Head(0)`, `ReadFlux(ticks 0, max_index 1, linger ≈ 0)`.
  - FB counts intervals < 3 µs as HD and 4.5–8 µs as DD.
  - Then it restores the previous head and cylinder.
- **Close:** `Motor(0,0)`, then the port is closed.

**Not used by FB:** `GetInfo(1/7)`, `SetPin`, `EraseFlux`, `Source/SinkBytes`, `Update`, `SwitchFwMode`, `TestMode`.

**How FB reports disk change to the emulator:** only as a level. `isDiskInDrive()` returns `diskInDrive`, and `hasDiskChanged()` returns `!diskInDrive`. FB itself keeps no edge latch. See §5 for what that means for `ejectGapMs`.

### 2.2 `gw` host tools
- **Every open** (`Unit.__init__` → `reset()`):
  - set baud **10000** (`ClearComms`), then 9600, then close and reopen the port
  - `GetInfo(0)`.
  - Real GW treats the 10000-baud `SET_LINE_CODING` as "abort whatever is running, empty the buffers, go back to waiting for a command".
  - Ctrl-C in `gw read` also calls `reset()`.
- **`gw info`:** `GetInfo(0)` only.
- **`gw read`:**
  - `SetBusType(1)`, `Select(0)`, `Motor(0,1)`
  - one RPM `ReadFlux` (§1.4)
  - per track: `Seek(cyl)` (int8; int16 only beyond ±127), **`GetPin(26)` after every seek**, `Head(h)`, `ReadFlux` (**8-byte form** `[07 08 ticks max_index]`), `GetFluxStatus`
  - finally `Motor(0,0)`, `Deselect`.
  - After a seek to cylinder 0, `gw` *requires* TRK0 asserted (level 0), and for any other cylinder it requires TRK0 released, or it aborts.
  - If TRK0 is wrong at cylinder 0, it also sends `GetInfo(7)` and possibly `NoClickStep`.
- **`gw write`:**
  - same setup and RPM read
  - per track: `Seek`, `GetPin(26)`, `Head`, `WriteFlux` (4-byte form, `cue_at_index` / `terminate_at_index` from the image), the stream, 1 status byte, `GetFluxStatus`
  - then a verify `ReadFlux`.
  - `EraseFlux` only with `--erase-empty` / `--pre-erase`.
- **Only with flags:**
  - `--densel` / `--gen-tg43`: `GetPin(2)` / `SetPin(2, level)`
  - `gw delays`: `GetParams` / `SetParams`
  - `gw reset`: `Reset`
  - `gw bandwidth`: `Source/SinkBytes` + `GetInfo(1)`.

---

## 3. Device-side specification for `gw_device`

### 3.1 `GetInfo`
Reply: `[00 00]` + 32 bytes. Unused bytes are 0.

| idx | Layout | Values we report |
|---|---|---|
| 0 Firmware | `<4B I 4B 3H 14x>` | `fw_major=1`, `fw_minor=8` (current upstream), `is_main_firmware=1`, `max_cmd=22`, **`sample_freq=24000000`** (deliberate deviation from GW's 72 MHz, see §6), `hw_model=4`, `hw_submodel=2` (**V4.1**, a current model whose firmware answers pin 34), `usb_speed=0` (Full, as on a real V4), `mcu_id=0`, `mcu_mhz=240`, `mcu_sram_kb=512`, `usb_buf_kb=` stream buffer size |
| 1 BandwidthStats | `<4I 16x>` | `min_bytes, min_usecs, max_bytes, max_usecs` from the last Source/Sink |
| 7 CurrentDrive (and 8, 9 = unit 0, 1) | `<I i 24x>` | `flags`: bit 0 CYL_VALID, bit 1 MOTOR_ON (bit 2 IS_FLIPPY never set). `cyl`. With no unit selected: `NoUnit`. |
| other | | `BadCommand` |

`hw_model` must not be 0: `gw` treats 0 as an F1. No host gates behaviour on the model; the only exception is `gw update`, which fails cleanly at `SwitchFwMode`.

### 3.2 Command table

| Cmd | # | Accepted `len` | Behaviour |
|---|---|---|---|
| GetInfo | 0 | 3 | §3.1 |
| Update | 1 | – | `BadCommand` |
| Seek | 2 | 3 (int8) or 4 (int16) | Needs a selected unit, else `NoUnit`. `cyl < 0` or `> 83` → `BadCylinder`. (1) If the head position isn't "initialised" (after power-up, `Reset` or `SetBusType`), first step outward to 0, one step per cylinder. (2) Then step `|Δ|` times, waiting `step_delay` µs per step. A seek to the current cylinder does **no** steps. Every step with a disk present clears DSKCHG. Log each step for sound. |
| Head | 3 | 3 | 0/1, else `BadCommand`. |
| SetParams | 4 | 3 … 3+16 | `idx` must be 0 (Delays). Copy `len−3` bytes over the 16-byte delay struct; FB sends 10. |
| GetParams | 5 | 4 | `idx` 0, `nr ≤ 16` → `nr` bytes. |
| Motor | 6 | 4 | Unit range as Select (IBM-PC 0–1, Shugart 0–3; Shugart units share one motor line, as GW), else `BadUnit`. On, from off: wait `motor_delay` ms before the ACK. Log it. |
| ReadFlux | 7 | **8 – 12** | Optional `max_index_linger` defaults to 500 µs. §3.4 |
| WriteFlux | 8 | 4 – 8 | Optional `hard_sector_ticks`: accept and ignore. Write-protected or no disk → ACK `Wrprot`. §3.5 |
| GetFluxStatus | 9 | 2 | ACK = status of the last read/write/erase. |
| GetIndexTimes / SwitchFwMode | 10 / 11 | – | `BadCommand` |
| Select | 12 | 3 | Bus not set → `NoBus`. Out of range for the bus (IBM-PC 0–1, Shugart 0–3) → `BadUnit`, as GW. **Any valid unit selects our one drive** (§6), so whatever cable a locked-down config picks, it works. |
| Deselect | 13 | 2 | `Okay` |
| SetBusType | 14 | 3 | 0 none, 1 IBMPC, 2 Shugart; >2 → `BadCommand`. A change of bus type: motor off, deselect, head position "uninitialised". |
| SetPin | 15 | 4 | Pin 2 (density select): store the level, `Okay`. Others → `BadPin`. |
| Reset | 16 | 2 | Factory delays, bus = none, motor off, deselect, head position uninitialised. **The physical head cylinder, the disk and the DSKCHG latch are kept**: those belong to the drive, not the controller. |
| EraseFlux | 17 | 6 | No disk or write-protected → `Wrprot`. Otherwise ACK, wait/log `ticks`, status byte 0. **Doesn't change the image.** |
| SourceBytes / SinkBytes | 18 / 19 | 10 | Bandwidth test; Sink returns a status byte. |
| GetPin | 20 | 3 | ACK + 1 level byte. Pins: **26** TRK0 (0 at cylinder 0), **28** WRPROT (0 = protected; also 0 with no disk, like most PC drives), **34** DSKCHG (§3.3), **2** last `SetPin` value. Others → `BadPin` with **no** level byte. The selected unit is ignored. |
| TestMode | 21 | – | `BadCommand` |
| NoClickStep | 22 | 2 | If not at cylinder 0, seek to 0 first (real steps). Then a "step outward" that the drive ignores: **clear DSKCHG if a disk is present**. Always end at cylinder 0, `Okay`. Never return `BadCylinder` (GW uses that to mean the head really moved to −1). |
| > 22 or wrong `len` | | | `BadCommand` |

### 3.3 Disk-change latch (pin 34)
- **Set (level 0):** at power-up, and whenever the disk is ejected. It stays 0 while the drive is empty.
- **Cleared (level 1)** only by a step pulse while a disk is present. That means a `Seek` that actually moves, the recalibration steps, or `NoClickStep`. Inserting a disk doesn't clear it.
- This is exactly what FB's poll expects:
  1. it sees 0
  2. it does `NoClickStep` or a ±1 seek
  3. it sees 1 → "disk in"
- Invalidate the cached track MFM on every eject and insert.

### 3.4 ReadFlux (from GW firmware semantics)
1. **ACK first.** Reply `[07 00]`. Then stream flux, then a single `0x00`.
2. **Time origin.** Start at a random rotational offset (realism). Each 100,000 DD cells (200 ms) passes the index point.
3. **Index opcode.**
   - When the timeline crosses the index point, emit `FF 01 <N28>` *before* the next flux byte.
   - N = ticks from the **sample cursor** (the last emitted flux, plus any `Space`) to the index pulse. The opcode does not move the cursor.
4. **Encoding.**
   - 1–249: one byte.
   - 250–1524: `250 + (t−250)/255`, then `1 + (t−250)%255`.
   - Longer: `FF 02 <N28: t−249>` then `249`.
   - `N28` = 4 bytes, `1 | (N<<1)`, `1 | (N>>6)`, `1 | (N>>13)`, `1 | (N>>20)` (each truncated to 8 bits).
5. **Termination.**
   - Stop at `ticks` (if non-zero) or `linger` ticks after the `max_index`-th index (if `max_index` is non-zero), **whichever comes first**.
   - With both 0 there's no limit (only a comms reset stops it; not used by our hosts).
6. **No disk.**
   - With `max_index ≠ 0`: real GW waits **2 s** for an index, then sends just `0x00`, status `NoIndex`.
     - **Answer immediately** instead (`[07 00]`, `00`, status `NoIndex`).
     - Reason: FB's stream reader gives up after about 10 consecutive ~15 ms read timeouts (~150–200 ms of silence), then sends `GetFluxStatus` while the device is still mid-command. That would desynchronise the protocol.
   - With `max_index = 0`: real GW returns no flux and status `Okay` (never `NoIndex`).
     - Emit `Space` opcodes covering `ticks`, then `0x00`, status `Okay`.
     - FB doesn't care because it trusts DSKCHG.
7. **No long stalls mid-stream.** Keep gaps under ~50 ms (same FB timeout). Prepare the track's MFM before sending the ACK.
8. **Abort.** FB's "abort" only means it stops decoding and keeps reading until `0x00`. The device always finishes the stream.

### 3.5 WriteFlux
1. Write-protected or no disk → ACK `Wrprot`, no data phase.
   - Real GW with `cue_at_index` and no disk would wait 2 s and then report `NoIndex` in the status byte.
   - The ACK is the clearer answer, and FB handles it.
2. Otherwise ACK `[08 00]`. Then receive until `0x00`. Buffer the whole stream (FB ≈ 100 k bytes for one track; `gw` ≈ 1 rev) in PSRAM.
3. Decoder input:
   - 1-byte and 2-byte intervals
   - `FF 02 N28` Space (adds to the next interval)
   - `FF 03 …` Astable (no transitions for the preceding Space). Note: FB's own encoder emits a malformed **1-byte** Astable argument, but only for intervals > 150 µs, which MFM never produces. Skip robustly.
   - FB applies Amiga write precompensation (±140 ns DD) from cylinder 40.
   - `gw` appends a dummy 100 µs final flux (2-byte / Space form).
4. Decode (`lib/AmigaMfm`) and update the changed sectors in the image's RAM copy. They are saved to flash later (§6, "Write persistence").
5. Then send **one status byte** (0 = Okay, else an ack code), which is also returned by `GetFluxStatus`. FB waits at most **2.2 s** for it (2000 ms + 200 ms/byte read timeout).
   - If the byte comes later, FB has already moved on (it ignores the write's result), and the late byte is read as the reply to its next command. From then on host and device are out of step, and track reads fail.
   - **Seen on hardware (23 Nov 2026):** WinUAE (Amiga Forever) + FB. Creating one drawer on TEST_B took ~10 s; creating a second gave "TEST_B has a write error on disk block 888".
   - Cause: an earlier firmware saved each written track to its LittleFS file before replying. LittleFS can't update a file in place, so a write in the middle of an 880 KB image copies the rest of the file: **4.9 s** for one track at cylinder 40. Hence the RAM copy.

### 3.6 Comms reset, ZLP, watchdog
- **`SET_LINE_CODING` to 10000 baud** (handled in `lib/GwUsb`, as Greaseweazle's `cdc_acm.c`): abort any read/write/sink in progress, empty RX and TX, return to command-wait. FB never does this; `gw` does on every open. Ignore every other baud value, DTR and RTS.
- **ZLP:** GW sends a zero-length packet when a reply or the end of a stream exactly fills a 64-byte packet, otherwise some host drivers hold the last packet. Our USB link (`lib/GwUsb`) does the same.
- **Watchdog:** after `watchdog` ms (default 10 s) with no command, motor off and deselect, like GW. Log it as a motor-off event. FB re-sends `Motor on` at `watchdog/2`.

### 3.7 Factory delays (`gw_delay`, 16 bytes)
`select_delay 10 µs, step_delay 10000 µs, seek_settle 15 ms, motor_delay 750 ms, watchdog 10000 ms, pre_write 100 µs, post_write 1000 µs, index_mask 200 µs`.

FB overrides `step_delay` (3000 µs) and `motor_delay` (10 ms, or 750 ms during the density probe). Honour `step_delay` per step and `motor_delay` on motor-on. This keeps the timing realistic for the sound log, and stays well within the hosts' 2 s command timeouts (worst case 80 steps × 10 ms = 0.8 s).

---

## 4. Adafruit_Floppy as a worked example
- **What it shows:**
  - its own `hw_model` (8, "Adafruit Floppy Generic", now listed in `gw info`)
  - `fw 1.0`, `max_cmd 21`, **24 MHz** `sample_freq` on RP2040
  - GetInfo framed as 2 + 32 bytes
  - SetParams accepting partial delay structs.
- **It is *not* FloppyBridge-compatible:**
  - It accepts `ReadFlux` only with `len == 8`, so FB's 12-byte form would get `BadCommand`.
  - It reports pin 34 as READY, not DSKCHG.
  - It has no `NoClickStep`.
- It confirms the `gw` side only. FB compatibility rests on §2.1 and §3.

---

## 5. Consequences for the design

**Protocol details that are easy to get wrong:**
1. **ReadFlux** args are `u32 ticks, u16 max_index` plus optional `u32 max_index_linger`, `len` 8–12.
   - `max_index` is the number of index pulses after which the read lingers and stops.
   - "revs + 1" is just how `usb.py` chooses it.
   - FB always sends the 12-byte form.
2. **WriteFlux / EraseFlux** end with a **status byte**, not a sync byte. 0 = Okay.
3. **GetPin(2) / SetPin(2)** are used by `gw` with `--densel` / `--gen-tg43`, so we should accept them.
4. **Unit numbers:** invalid units return `BadUnit`. `NoUnit` means a command arrived with no unit selected.
5. **NoIndex** only applies to index-terminated reads (`max_index ≠ 0`). FB detects the empty drive through pin 34 anyway.
6. **The 10000-baud comms reset is used** by the `gw` tools on every open, so implement it.

**Disk-change timing:**
- **Eject:** FB notices within ≤ 500 ms (poll), or at the next forwarded Amiga step.
- **Insert:** FB notices within ≤ 3 s (empty-drive poll), or at the next forwarded Amiga step or `NoClickStep`.
- FB passes the state to WinUAE only as a level (`hasDiskChanged() == !diskInDrive`).
  - `ejectGapMs = 1500` comfortably exceeds FB's 500 ms poll.
  - Whether WinUAE latches the change before the emulated Amiga polls DSKCHG can't be checked from `reference/` (WinUAE's source isn't there).
  - If swaps are missed, raise the gap to about 3000 ms (`opt gap`).
- Expected press-to-new-disk latency: about `gap` + ≤ 3 s + the Amiga's own poll.
- **Measured on hardware (23 Nov 2026).** A host script sent FloppyBridge's open sequence and idle poll to the real device. It saw every eject and insert at the expected poll times.
  - **Gap of 1500 ms:** each eject was seen within ~0.15–0.5 s, and each insert at the next 3 s empty-drive poll (~1.7 s after the insert in that run).
  - **Gap of 300 ms:** the swap was **missed**. The empty spell fell between two 500 ms polls; the next poll found Disk Change latched, cleared it with `NoClickStep`, saw a disk, and reported no change. A real Greaseweazle behaves the same way.
  - **So the gap must exceed FB's 500 ms poll with margin.** The console warns below 1000 ms.

**FloppyBridge configuration:**
- The target needs **no configuration** beyond board = Greaseweazle. Amiberry's defaults (auto-detect, cable A, density Auto) must just work.
- Best: Drive A (IBM PC), which uses real DSKCHG.
- B works identically.
- DS0–3 also work, but FB then simulates disk change with periodic reads: slower, and more drive "noise" in the event log.

---

## 6. Decisions (22–23 Nov 2026)
**Policy:** emulate Greaseweazle in every respect, except where a deviation has **no compatibility risk and improves performance or robustness**. The target is a possibly locked-down Amiberry whose FloppyBridge settings can't be changed, so zero-configuration discovery matters most.

| Topic | Decision | Why |
|---|---|---|
| USB product string | **`Greaseweazle`** (iProduct; no interface string, as GW) | The only identity that FB's auto-detect accepts on Linux without borrowing a VID/PID (§1.6). A descriptive name such as `Greaseweazle-compatible (Retro Amiga Drive)` would **not** be found by auto-detect. |
| USB manufacturer | `Retro Amiga Drive` | We don't claim to be Keir Fraser. No host needs it except `gw`'s 20-point rule, which the VID/PID or serial rules can cover. |
| USB serial number | `GW` + chip MAC (hex) | Matches GW's serial format. Helps `gw` scoring and FB's Windows `\GW` rule on non-composite enumerations. |
| USB VID:PID | **1209:4D69** (Greaseweazle's own), approved by the project owner 22 Nov 2026 | Highest auto-detect score in FB (+20) and `gw` (20) on every OS, so a locked-down Amiberry finds it whatever its settings. Revisit before any distribution: the PID is assigned to the Greaseweazle project. |
| GetInfo model / version | V4.1 (4/2), firmware 1.8, main firmware | Behave as a real DSKCHG-capable board. No host gates on the model. |
| `sample_freq` | **24 MHz** instead of 72 MHz | Both hosts honour it (§1.2). It halves the bytes for DD streams (every interval is 1 byte), so no compatibility risk and a performance gain. |
| Stream pacing | Faster than real time (USB-bound) | Hosts work in ticks, not wall-clock. Shorter reads help Turbo mode and FB's background caching. |
| Bulk IN payload limit (0.49) | **63 bytes**, leaving the endpoint descriptor MPS at 64; one short packet completes each host read. No serial bytes or padding are added. | Explicit fidelity deviation: eliminate non-empty, unfinished host reads that Windows can cancel and discard (§6.1). CDC hosts consume the same byte stream; packet boundaries are below the serial protocol. Ordinary/stalled-reader checks and loaded L2 pass; see the results below. |
| Full-64 diagnostic pacing (0.42–0.48) | Retained through `usb packet 64` / `usb pace`: two ticks or a fixed microsecond gap at 4 KB boundaries | Timing gaps reduce failures but do **not** reliably cover reader stalls. On 0.48, 1.25 ms passes normal L2 but fails loaded L3-S; 2 ms also fails. The default 63-byte packets are short and therefore bypass this guard. |
| Units / cable | Any valid unit on either bus is our drive | A real GW would reach a missing drive on the other cable position. Being lenient removes a configuration trap; no host relies on an empty B. |
| No-disk `ReadFlux` (`max_index ≠ 0`) | Answer `NoIndex` immediately (GW waits 2 s) | GW's 2 s of silence desynchronises FB's 15 ms-timeout reader (§3.4). This is safer. |
| Mechanical timing | Honour `step_delay`, `motor_delay`, the watchdog and recalibration steps as GW does | Fidelity. It also gives the sound log real timing. Worst case is well under the host timeouts. |
| `ClearComms` (10000 baud), ZLP, delay struct, ack codes, termination rules, pin polarities | Exactly as GW | Fidelity. |
| WRPROT with no disk | Reports 0 (protected), like typical PC drives | Real-drive behaviour. |
| Write persistence | Image files are read whole into PSRAM on insert (~260 ms for 880 KB). WriteFlux updates that copy and replies at once. A storage task saves the changed span to the file 1.5 s after the last write, and on eject. While the file loads, the drive reports no disk and keeps Disk Change latched. | A real GW replies once the flux is on the disk. Waiting for LittleFS (5–8 s per save) breaks FB's 2.2 s timeout (§3.5). Measured: worst WriteFlux reply 563 ms while a save is running, ~140 ms otherwise. **Risk:** sectors written in the last ~1.5 s plus the save time (up to ~8 s) are lost on a power cut. LittleFS commits each save atomically, so the file is never half-updated. The status LED shows red until everything is saved; the console has `sync` and shows `unsaved sectors`. |
| Update / SwitchFwMode / TestMode / GetIndexTimes | `BadCommand` | Not applicable. `gw update` fails cleanly. |
| USB stack and descriptors (25 Nov 2026) | A port of GW's own USB stack (`core.c`, `config.c`, `cdc_acm.c`, `hw_dwc_otg.c`): the same non-composite CDC-ACM descriptors, endpoints and line-coding handling. A stream's ACK is a standalone short packet (corrected in 0.46); body packets use the payload limit above (63 by default; full-64 mode is diagnostic). Device release 1.00 as GW. | Fidelity; it replaced TinyUSB (§6.1). |
| USB serviced during mechanical delays | Control requests (e.g. SET_LINE_CODING) are answered and queued output keeps flowing while a seek, settle or motor spin-up runs. A real GW is busy-waiting then. | No host relies on control requests being delayed; answering promptly avoids control-transfer timeouts. |
| Clear comms frees a stuck IN transfer | On clear comms, data the controller is still holding for a host that went away (e.g. a closed port mid-stream) is discarded, the IN endpoint is disabled and its FIFO flushed. Input the host sends after the clear-comms is kept. | Robustness: otherwise the stale data would be the first thing the next session reads. |
| Bus reset | As GW's `floppy_reset()`: a comms reset that also stops the motors and deselects. | Fidelity. |
| Host stalls (25 Nov 2026) | If the host takes no output (a reply or stream) for 3 s, or sends none of a WriteFlux's or SinkBytes' data for 3 s, the drive drops that output (or abandons the write: nothing reaches the disk), logs ABANDONED and waits for a command. GW waits forever. | FloppyBridge gives up after 2.2 s and never sends clear comms, so after an emulator quits mid-read or mid-write a real GW (and our drive before this) hands the next session a stale stream or swallows its first command. Measured: an emulator quitting mid-read/mid-write and reopening 4 s later now gets a clean GetInfo; within 1 s it still sees stale data, as with GW. No host pauses 3 s inside a stream. |
| CLEAR_FEATURE(ENDPOINT_HALT), GET_STATUS(interface/endpoint) | Answered: CLEAR_FEATURE clears any STALL and restarts the endpoint's data toggle at DATA0; GET_STATUS returns zero. GW STALLs both. | A host "resetting the pipe" after an error then stays in step with the device instead of getting a STALL. No host relies on the STALL. |
| DTR (SET_CONTROL_LINE_STATE) | Recorded, no effect on the protocol (as GW). Shown on the console and in the web UI's screen bar (USB icon: a plug for a computer, a computer for an emulator, none without a computer) as "emulator connected": DTR raised and a command within the last 5 s. Changes are logged (`usb: …`). | FloppyBridge and `gw` raise DTR while the port is open; Windows drops it on close (measured), but FloppyBridge on Linux/macOS clears `HUPCL`, so DTR stays raised after it closes: hence the activity check. |

### 6.1 USB stack: why TinyUSB was replaced, and what was found (25 Nov 2026)

**Current status (27 Nov 2026, firmware 0.52):** [Issue #1 is resolved for the default configuration](usb-packet-loss.md). Windows CDC receive-buffer flow control cancelled reads containing received data; the serial application lost that partial payload. Default 63-byte packets avoid the observed window, with endpoint MPS 64 and unchanged protocol bytes. `usb packet 64` / `63` save a compatibility choice across restarts. Full-64 can still reproduce the Windows fault. The dated investigation below preserves earlier hypotheses and failed candidates, not current open blockers; TinyUSB and FIFO bring-up faults were separate fixes.

- **Trigger.** `tools/latency_probe.py`, written to measure USB reply latency, saw firmware 0.1 (TinyUSB 0.21 through Arduino-ESP32) ACK a ReadFlux and then send nothing, until reset. Separately, and reproducibly: a host that closed the port mid-stream and then sent clear comms left the drive deaf, because TinyUSB's `tud_cdc_n_write_clear()` empties the FIFO that an in-flight transfer is still reading, so the IN endpoint stays claimed for good.
- **Decision (project owner).** Port the Greaseweazle firmware's own USB stack (`lib/GwUsb`, `main/usb_dwc2.*`), polled by the protocol task alone.
- **Faults found and fixed while bringing it up** (firmware 0.2–0.14):
  1. **FIFO size.** Sizing the FIFOs for 256 words without reprogramming `GDFIFOCFG` overran the 200 words the controller reports (`GHWCFG3`): the bulk IN endpoint wedged on the first multi-packet transfer.
  2. **Interleaved FIFO access.** The interrupt handler (masking itself in `GAHBCFG`) and the console's register dump could touch the controller in the middle of a FIFO packet. Symptoms, a few times an hour under back-to-back reads: a whole packet left in the FIFO while the host was NAKed, words left over after a "complete" transfer, a zero byte in the middle of a flux stream. Fixed by atomic FIFO access and by keeping every controller access in the protocol task.
  3. **Mid-stream flushes (bring-up history).** The protocol flushed whenever its 2 KB buffer drained, creating short packets within streams. This was changed to end-of-reply/stream flushes to follow real GW. The later 0.49 default of 63-byte packets is a separate, deliberate transport deviation for the Windows cancellation bug, not a reintroduction of that protocol-buffer flush.
- **A test artefact.** The first probe changed pyserial's `timeout` before every read. On Windows that calls `SetCommState`, so `usbser` sent SET_LINE_CODING and SET_CONTROL_LINE_STATE to the drive hundreds of times per stream. With that flood, Windows sometimes held a completed read for exactly 60 s, although the drive had delivered every byte. No real host does this; the probe now sets its timeouts once. Some of the 0.1 stalls were probably this artefact, so not every 0.1 failure can be blamed on TinyUSB; the clear-comms deafness was real.
- **Result (0.14 and 0.16):** 15 minutes of back-to-back FloppyBridge-style reads, 2,596 reads, 327 MB, no timeout, no corrupt stream (every revolution exactly 4,800,000 ticks), worst reply 31.9 ms; T2–T9 pass.
- **Multi-packet IN transfers (0.18–0.19).** Loading up to 6 packets per transfer made streams about 37 % faster (640 KB/s against 475 KB/s) and passed a 15-minute soak on 0.18. On 0.19 the next soak lost one 64-byte packet in 397 MB: one revolution came up exactly 6,144 ticks (64 gap bytes of 96 ticks) short, although the controller reported the packet sent and nothing was reloaded or flushed. Firmware 0.20 is back to one packet per transfer, as GW (`usb batch` now selects the batch limit for diagnostics; the default remains one packet). 475 KB/s is about twice what FloppyBridge needs to keep up with a real drive.
- **Initial investigation: packets lost while the drive scans for Wi-Fi networks (0.29–0.36, 26 Nov 2026).**
  - **Historical scope:** the observations and hypotheses in this initial section predate the host traces. The later captures identify the cancellation source; the current resolution is linked above.
  - **Symptom:** with the drive connected to a home network and scanning, L1 streams now and then lack whole 64-byte packets. Dumped streams (`latency_probe.py --dump`) were short by exactly 64, 128 (two consecutive) or 512 (eight consecutive) flux bytes, ending on a packet boundary, with everything else identical. This is the 0.19 signature.
  - **What the drive sees:** every packet acknowledged, no reload, no leftovers, no IN timeout condition, and no CLEAR_FEATURE(ENDPOINT_HALT) from the host (counted from 0.36, `usb`). The stream generator reads the clock only once per read, so the bytes are lost in transport.
  - **No failures observed in these particular runs:** ping traffic to the drive (39 MB, 0); a flood of UART console output (412 KB, 0); the PC's second USB Wi-Fi adapter scanning on the same xHCI root hub (with drive scans, 197 MB, 0). These clean samples did not establish immunity to those loads.
  - **Rates:** 0.29–0.31: 1–4 per 100 s while scanning. 0.34 (FIFO loops in IRAM): 0 in 50 scans, then 1 in 230. 0.35 (enable and fill in one IRAM critical section): **34 in 1,800 s (623 scans)**, most of them after the first 1,000 s. 0.36 (0.35 plus a diagnostic counter only): **0 in 1,800 s (612 scans, 587 MB)**; the same build with the USB connected directly to the board, not through the hub: **2 in 1,800 s (630 scans, 639 MB)**, both 128-byte holes, so the hub is not the cause. So either something in the environment varies, or it is a timing race whose odds depend on code layout.
  - **Not the test tool:** an independent checker (C#, raw Win32 `ReadFile`, no pyserial, sharing no code with `latency_probe.py`) reproduces it with SourceBytes, whose every byte is known from the seed: 3 holes of exactly 64 bytes in 251 MB, **without Wi-Fi scans** (the drive only connected).
  - **Alignment in the early 0.34–0.37 samples:** all 44 measured hole ranges contained a multiple of 4096 bytes from the reply start. Later ACK and packet-pattern changes moved this alignment:
    - 5 SourceBytes holes, located exactly (e.g. 176128, 221184, 229376, 245760, 323584).
    - 39 flux holes from 0.34–0.37, through the hub and direct. In flux a hole can only be placed within a range, because gap filler repeats, so a shifted run matches itself. Every range contains a 4096 multiple, and most are exact (20480, 49152, 65536, 94208, …).
    - Holes of 128 and 512 bytes start there too.
  - **Not the drive's buffers:** the 4 KB IN ring carries its position over from one reply to the next. In 0.37 the protocol's output buffer, which restarts at each reply, went from 2048 to 1,500 bytes, and the holes stayed on 4096 boundaries (L3 1,800 s: 2 holes in 741 MB, at 229376 and 176128).
  - **Initial inference at 0.37:** short packets restart the host's USB transfer boundaries. The observed 4 KB alignment suggested loss at read handoffs but did not yet distinguish the host from the device. Subsequent ETW byte accounting and symbolised stacks on this same PC located the discard in the Windows cancellation path; a second PC or wire analyser was not required for that diagnosis.
  - **Bursty:**
    - 0.37 L1 right after flashing: 4 holes in 180 s, no scans.
    - Then 0 in 480 s.
    - So short runs can't compare settings. A 16 KB `SetupComm` receive buffer gave 0 in 240 s, but so did its control run.
  - **Comparison proposed at 0.37:** try a real Greaseweazle or another host/OS. Neither was available. Host-stack tracing subsequently separated the captured host discard from device transmission; cross-host and real-GW compatibility comparisons remain unperformed.
  - **Kept as hardening:** the FIFO loops, the endpoint enable and the fill run from IRAM in one critical section (`start_in()`, `read_packet()`); GW's register order is unchanged. Its effect is not proven.
  - **Tried and dropped (0.32–0.33):** enabling the endpoint with NAK set and clearing NAK after the fill. On EP0 it stopped enumeration; on the bulk endpoint no reply was ever sent.
  - **Next steps recorded at 0.36:** longer soaks, another host or an analyser, and an antenna-position comparison. The later ETW capture below locates one loss at a host cancellation; another host or real GW was unavailable for this follow-up.
  - **0.38 experiment, dropped:** a ZLP every 2,048 full-packet bytes forced early host-read completion. This did not fix the loss: L3 with scans lost 640 bytes at reply offset 233472 (114 × 2048) after 6.1 s, then 64 bytes at 34816 (17 × 2048) after 9.3 s. The holes moved to the new host-transfer boundaries. This implicates the transfer handoff rather than a hard-coded 4 KB device buffer, but still does not identify which side is at fault. The normal end-only flush behaviour was restored.
  - **0.39–0.40 experiments, dropped:** preloading the bulk FIFO before enabling its endpoint (0.39) stopped bulk replies. Setting global IN NAK while enabling/filling, then clearing it (0.40), still lost 2,880 bytes at reply offset 376832 after 6.6 s. Raw Win32 `ClearCommError` reported no host serial error. Neither change was retained.
  - **0.41–0.42 workaround:** leave the endpoint unarmed for two RTOS ticks (about 1–2 ms) after each 4,096 full-packet bytes. The normal enable/fill sequence and end-only flush stay unchanged. The count resets on a short packet, bus reset and output cancellation; recovery reloads are not new bytes. `Link::discardOutput()` now resets the controller even between transfers, so clear comms cannot retain a previous stream's pacing state.
    - **Comparison under Wi-Fi scans:** unmodified 0.37, L3 300 s: 126.4 MB SourceBytes, 3 corrupt transfers (64, 960 and 512 bytes missing at offsets 208896, 180224 and 372736); 25.5 MB flux, 0 corrupt. Paced 0.41, L3 300 s: 108.0 MB SourceBytes and 21.1 MB flux, 0 corrupt, no host serial errors.
    - **0.42:** native tests 125/125; L1 60 s: 172 reads, 17.7 MB flux, 0 corrupt, 0 timeouts, worst reply 43.2 ms (baseline 41.6 ms). Mean full ReadFlux time 260.9 ms versus 217.3 ms, reflecting the throughput cost. T12 mid-read/mid-write session recovery passes. **L2 with connected Wi-Fi, back-to-back scans and 1,400-byte ping, 1,800 s: 5,145 reads, 533.3 MB flux, 0 corrupt, 0 timeouts, worst reply 48.7 ms; the 1,830 s scan-load window completed 630 scans, 0 refused; controller reloads 0, leftovers 0, IN/OUT pipe resets 0.** Setup AP was off; no AP client participated. **Independent L3 on 0.42 with scans and ping, 600 s: 423 SourceBytes transfers (221.8 MB) and 423 ReadFlux reads (43.6 MB), 0 corrupt in either; the 630 s scan-load window completed 216 scans, 0 refused, and the controller still showed 0 reloads/leftovers/pipe resets.**
    - **Diagnosis at 0.42:** these experiments implicated timing at host-read handoffs, without distinguishing a Windows/host-controller fault from a device-controller response. The host-cancellation capture below subsequently located one loss. Keep multi-packet IN transfers disabled until separately validated.
  - **Initial root-cause follow-up (0.43–0.46).** Runtime pacing/batch controls permit comparisons on the same firmware. The USB task alone applies them; the console never accesses controller registers. New diagnostics compare DATA0/DATA1 progression with the transfer's packet count, and check for premature or duplicate completion. All three counters stayed zero during corrupt transfers, as did reloads, FIFO leftovers and pipe resets. The compiled FIFO routine also contains the required Xtensa `MEMW` barriers. These observations alone did not prove that the host received every byte.
    - **Matching vendor evidence, not proof for this board.** [SEGGER's CDC investigation](https://kb.segger.com/CDC#CDC-ACM_issues_on_Windows_10) used a hardware analyser to find packets received on the wire but missing from a Windows application; delays helped. An [ST investigation](https://community.st.com/stm32-mcus-embedded-software-32/usb-cdc-packet-loss-at-high-data-rates-160879) reproduced silent full-speed packet loss and also reports a fixed 16 KB Windows receive buffer. This makes the Windows receive path the leading hypothesis here, without identifying its exact failing component. Current test host: Windows 11 Pro build 26300, `usbser.inf` and `usbxhci.inf` drivers 10.0.26100.9974. No driver or registry settings were changed.
    - **Host read pattern matters.** With six-packet transfers and pacing disabled, a preallocated 524,290-byte buffer and one blocking `ReadFile` for ACK plus SourceBytes passed 180 s / 186.1 MB. Returning immediately to the original partial-read checker on the same settings failed in 6.4 s. Blocking 64 KB payload reads still failed in 16.5 s (704 bytes missing at 409600). After the separate-ACK correction below, reading the ACK first and then the whole payload in one blocking call passed 120 s / 123.7 MB. These are SourceBytes-only diagnostic runs, not L3 or flux-soak passes; changing read size also changes the host's USB scheduling.
    - **Not simply user-space garbage collection or a tunable queue size.** Source-only partial reads with `GC.TryStartNoGCRegion` active still lost 384 + 64 bytes in the first transfer. `GetCommProperties` reports a 16 KB receive queue; `SetupComm(1 MiB, 4 KiB)` succeeds but leaves that reported size unchanged, and loss recurs within 5 s. `IOCTL_SERIAL_GET_STATS` returns zero byte counters even after megabytes: its zero error counters are not useful evidence.
    - **Framing correction (0.46), independently useful but not the loss fix.** Real GW's [`floppy_end_command()`](https://github.com/keirf/greaseweazle-firmware/blob/96cdb365c7be6bfd2af16db5a99eefd858d9eaf9/src/floppy.c#L692-L701) sends the two-byte ACK as its own short USB packet before ReadFlux/SourceBytes data. We had coalesced it with the first data packet. The protocol now flushes the ACK, and the link backpressures subsequent writes until that pending flush is staged, including when the endpoint is busy. Body packets remain full-sized until the end. Regression checks fail before this fix and pass after; native total is 128/128. Unpaced loss still occurs: 1,344 bytes missing at reply offset 491522 = body offset 491520 (120 × 4096). Moving the short-packet boundary therefore moves the hole's alignment too. This further implicates a read-transfer handoff, but does not identify its faulty component.
    - **Rejected faster pacing/batching candidates:** each failure is a SourceBytes mismatch under back-to-back drive scans. A short clean run is insufficient, as the six-packet / 2 ms result demonstrates.

      | Candidate | First mismatch / result |
      |---|---|
      | One packet, 64 / 256 / 512 / 768 µs pause | 19.8 / 12.0 / 10.4 / 67.2 s |
      | Wait for next USB frame / fresh NAK | 82.0 / 33.8 s; neither wait timed out |
      | Original two-tick pause shifted by 2 KB | 142.4 s; hole still at an actual 4 KB boundary, not the pause location |
      | Six packets, original two-tick pause | 6.9 s; 3,840 bytes missing |
      | Six packets, precise 2 ms pause | 168.5 s; 2,176 bytes missing |
      | Two packets, original two-tick pause | 38.5 s; 64 bytes missing |
      | One packet, precise 1 ms pause (0.43) | 180 s clean, 68.2 MB SourceBytes + 13.5 MB flux; insufficient validation |
      | One packet, precise 1 ms, yield then wait for remainder (0.47) | **214.2 s: 896 bytes missing**, after 81.8 MB SourceBytes; 16.2 MB flux clean. Its ~7% short-benchmark throughput gain is rejected. Measured gaps 1000/1001/1146 µs min/mean/max; completion diagnostics normal. |
      | One packet, precise 1.25 ms (0.47) | 600 s clean, 429 transfers: 224.9 MB SourceBytes + 44.1 MB flux; gaps 1250/1251/1340 µs. A candidate, not proof of immunity to host stalls. |

      Batches were capped at the remaining bytes to each 4 KB boundary; no controller transfer crossed a guard boundary. Event-based and shifted waits were dropped from the driver after these experiments. Multi-packet transfers remain disabled by default.
    - **Deliberate reader pause (0.47–0.48).** `-SourcePauseMs 100` waits 100 ms after each SourceBytes ACK before reading payload, exercising the host queue without changing timeouts or cancelling I/O. Unpaced: the first transfer loses 128 bytes at body offset 16,384 (the reported host queue size). The original two-tick pause also fails: 256 bytes at offset 36,864, after 7 transfers / 13.3 s. A 1.25 ms pause passes **600 s with drive scans: 222.8 MB SourceBytes + 43.8 MB flux**, then 0.48 passes **loaded L2 1,800 s: 551.3 MB flux**, but **fails L3-S with scans and ping at 10.4 s**, losing 2,112 bytes at body offset 438,272. A fixed 2 ms delay also fails after 37.3 s (192 bytes at offset 16,384). These results reject timing-only pacing as a reliable stalled-reader fix, despite the clean normal soaks.
    - **Structural packet-pattern experiment (0.49).** Limit payloads to 63 bytes while retaining the legal 64-byte endpoint MPS. A [short packet completes the host USB transfer immediately](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/usb/ns-usb-_urb_bulk_or_interrupt_transfer), so a read does not sit partly filled across multiple data packets. The link now accepts a sub-MPS transfer limit without rounding it to zero; every serial byte is preserved, including ring wraps and exact multiples of 63 (no extra ZLP). The new regression fails before the change and all 128 native tests pass after. This is a deliberate exception to real GW's full-packet body pattern; descriptors, ACKs and flux/SourceBytes data are unchanged. Hardware validation is in TEST_PLAN.
      - **Compatibility check:** FloppyBridge's [`readData()`](https://github.com/RobSmithDev/FloppyDriveBridge/blob/710fa15cb200303f8c4bde1c931786175f301a68/floppybridge/GreaseWeazleInterface.cpp#L955-L979) reads the available serial bytes, queues the actual returned count and detects the flux terminator by value. Its Windows/POSIX serial adapters operate on byte counts, not USB packet boundaries. GW's Python reader likewise accumulates serial bytes until the terminator. These source checks support the packet-pattern exception; they are not a substitute for the hardware integrity and latency tests below. Reference sources were read, not copied into the firmware.
      - **Compatibility scope:** 63 is the USB packet payload, not a new serial-message size. The descriptor maximum remains 64 and CDC clients receive the same bytes. A direct bulk-USB client that assumes full 64-byte packets, rejects short transfers, or treats one USB transfer as a whole protocol reply could require changes. The intended FloppyBridge/GW serial clients do not make those assumptions in the reviewed code. Other operating systems and emulator GUIs have not been exercised on hardware here. More USB completions can increase host CPU overhead; the measured throughput comparison is not a host CPU benchmark.
      - **Retained compatibility override (0.52):** keep 63 as the default, but retain `usb packet 64` as a saved choice for other host devices. `usb packet 63` saves the default choice again. Both use the persistent enum setting `usb.packet` (`set`/`get` also work); `reset usb.packet` removes the stored override and returns to 63. The USB task applies the loaded selection before connecting at startup and handles runtime changes through its existing atomic request queue. Close the emulator before changing it. Batch and pacing remain temporary; selecting 64 does not remove the diagnosed Windows risk or change the endpoint descriptor. Existing native transport checks cover both payload limits; this change adds configuration persistence, not a new packet pattern.
    - **Host cancellation mechanism located (27 Nov 2026, 0.47).** The owner supplied elevation for a metadata-only ETW capture (`temp/issue1-trace-20261127/AmigaDriveIssue1-e5c5bd8b_000001.etl`). No ETW events were lost. SourceBytes requests 1–18 each completed 524,290 USB bytes (2-byte ACK + 524,288 payload). Request 19 lost one 64-byte packet at body offset 98,304. Its accounting is:

      | Path | Bytes, including ACK |
      |---|---:|
      | Successful bulk IN completions | 524,226 |
      | Partly filled, **cancelled** bulk IN completion | **64** |
      | Total received by the host USB stack | **524,290**, exactly the complete reply |
      | Serial application | 2-byte ACK + 524,224 payload; exactly 64 missing |

      The cancelled URB starts at the exact hole: 98,304 payload bytes preceded it. Its status is `USBD_STATUS_CANCELED` (`0xC0010000`), NTSTATUS `STATUS_CANCELLED` (`0xC0000120`), **actual transfer length 0x40**. Windows issues xHCI **Stop Endpoint** (TRB type 15), followed by **Set TR Dequeue Pointer** (type 16), to the drive's bulk IN endpoint (slot 27, endpoint context 7 = USB endpoint 0x83). The discarded bytes had therefore reached the host; this captured loss is not a missing device transmission. Independently regenerating the LFSR from the saved seed verifies that the dump is exactly the expected response with bytes 98,304–98,367 removed. The checker calls neither CancelIo nor PurgeComm nor changes timeouts/line coding during the transfer. No device PID/completion/FIFO/reload/pipe-reset anomaly accompanied it.
      - **What is established:** a host cancellation drops data from a partially completed USB read before it reaches the serial reader. This explains the acknowledged packets, whole-packet holes at read boundaries and why letting Windows finish a cancellation before offering more data helps.
      - **Limit of this first trace:** it did not identify the internal caller or explain why the partial payload was not preserved. The later stack capture below resolves that gap for a reproduced failure; neither trace proves every historic corruption had the same cause.
      - The [xHCI specification §4.6.9](https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/extensible-host-controler-interface-usb-xhci.pdf) describes endpoint stopping and dequeue repositioning. We infer the data-loss mechanism from the captured partial cancellation and exact byte accounting, rather than from the specification alone.
    - **Cancellation source identified (27 Nov 2026, same 0.49 firmware).** A WPR trace adds kernel image rundown and stacks on xHCI command events. Two initial captures (120 s with all USB stacks; 180 s with narrower stacks and ping) did not reproduce corruption; they recorded the expected zero-byte cancellations on port close. A stronger diagnostic run (`usb packet 64`, `usb pace 0`, `usb batch 6`, checker `-SourcePauseMs 1000`, scans and ping) reproduced a **192-byte hole in the first SourceBytes transfer**. The trace loses no events. Successful USB completions total **524,098 bytes**, and the cancelled completion contains **192**, accounting for all **524,290** expected bytes including ACK. The cancelled span starts at payload offset **102,400**; independently regenerating seed `052e0681` confirms that the dump is exactly the expected payload minus bytes `[102400,102592)`.
      - **Dynamic caller evidence:** the Stop Endpoint command at 15:48:25.789926 NZDT has the symbolised chain `usbser.sys!UsbSerStopUSBReadWorker → WdfIoTargetStop → FxIoTarget::_CancelSentRequests → IoCancelIrp → USBXHCI`. The matching partial cancellation completes 0.1829 ms later on endpoint 0x83 (slot 33, endpoint context 7). The normal application-close cancellations occur separately, about 3.5 s later, with zero payload. This identifies the driver worker initiating the data-losing cancellation, rather than merely observing its completion.
      - **Trigger from the matching installed binary:** Microsoft symbols match `usbser.sys` 10.0.26100.9974 (PDB GUID `CDA91E32-4FF6-10EB-3C9B-74D4500B0314`, age 1). Static analysis of `UsbSerEvtReadPipeComplete` shows it scheduling `UsbSerStopUSBReadAsyn` when buffered occupancy exceeds `(capacity >> 2) + (capacity >> 1)`, i.e. 75% for this buffer. The read worker restarts reception at or below 50%. The asynchronous stop worker calls `WdfIoTargetStop` with `WdfIoTargetLeaveSentIoPending`. Field meanings follow the buffer-copy/consumption instructions; live occupancy and private type information were not recorded. Do not infer an exact internal capacity from the earlier `GetCommProperties` result alone.
      - **Why stopping loses the partial payload:** Microsoft's [continuous-reader stop implementation](https://github.com/microsoft/Windows-Driver-Frameworks/blob/b6191d9543441329154da32f7ab9bdd97228dd3c/src/framework/shared/targets/usb/fxusbpipe.cpp#L1239-L1250) overrides the requested stop action to cancel outstanding reads. Its [completion routine](https://github.com/microsoft/Windows-Driver-Frameworks/blob/b6191d9543441329154da32f7ab9bdd97228dd3c/src/framework/shared/targets/usb/fxusbpipe.cpp#L285-L304) calls the driver's data callback only on success; cancellation bypasses it. Together with the live cancellation stack and exact byte accounting, this identifies a receive-buffer flow-control cancellation path that drops already received bytes. It is a host-side failure for the captured transfer, not a missing device transmission. It does not establish identical behaviour on every Windows/WDF version or explain every historic failure.
      - **Evidence:** `temp/issue1-stacks3-20261127/{usb-stacks.etl,events.xml,accounting.json,usb-event-stacks.jsonl,root-cause.txt}` and the seeded dump; matching-symbol lookup and binary analysis are also under `temp/`. The root report checks the endpoint, caller, timing, sums and exact hole. Firmware was not reflashed; packet 63 / batch 1 / diagnostic pace 1250 were restored (short packets bypass pacing). A countercheck in default mode with the same **1,000 ms host pause**, scans and ping passes **60 s: 37 SourceBytes transfers (19.4 MB) + 37 flux reads (3.7 MB), 0 corrupt**. The driver returned to idle with the original disk and no unsaved sectors.
    - **Repeatable diagnostics:** `tools/usb_trace.ps1` captures a circular, transfer-metadata-only ETW trace around `usb_check.ps1 -StopOnError`; it needs an elevated PowerShell. See [Microsoft's capture procedure](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/how-to-capture-a-usb-event-trace). Decode with `tracerpt TRACE.etl -of XML -o events.xml -summary summary.txt -y`, check `Events Lost = 0`, then run `python tools/usb_trace_analyse.py events.xml --json accounting.json`. The analyser identifies the drive/endpoints from rundown and accounts for the checker's 10-byte SourceBytes commands, including cancelled completions. Compare cancelled body offsets/lengths with the seeded SourceBytes dump, not just its final length. Optional `-SourcePauseMs 100` on either checker or trace delays the host reader after each ACK to exercise receive-buffer pressure. Save dumps before changing settings; restore `usb packet 63` and `usb batch 1` after a full-packet test. The first non-elevated capture attempt was denied; elevated capture subsequently succeeded. All investigation trace sessions have been stopped. Capturing callers additionally requires stacks and image rundown, as in the WPR profiles retained under `temp/`; the logman helper alone does not collect stacks.

    - **Full-64 firmware alternative rejected (0.50, 27 Nov 2026).** An optional mode sent a ZLP after **every** full 64-byte data packet, rather than the earlier 2 KB boundary experiment. Portable tests checked alternating 64/0 transfers, byte preservation over ring wraps, no duplicate final ZLP, ACK isolation and dropping a pending terminator on abandonment: 130/130 native tests and ESP-IDF build/flash passed. On hardware, however, scans/ping with `-SourcePauseMs 1000` lost a full **64 bytes after 7.9 s**, in SourceBytes request 2. A narrower WPR capture reproduced it in request 1 after 5.5 s: **524,226 successful USB bytes + 64 cancelled = 524,290**, with the exact hole at body offset **12,352**. Seed `59fca6bd` independently verifies the removed span `[12352,12416)`. No ETW events were lost. The cancellation stack again starts in `UsbSerStopUSBReadWorker`; 8,191 successful 64-byte IN completions demonstrate that the ZLP termination was working. The cancelled packet arrived **before its ZLP**: the two bus transactions are not atomic. There were no device PID/early/duplicate, FIFO/reload or pipe-reset errors. The experimental API, mode and tests were removed; snapshots and evidence remain under `temp/issue1-050-experiment/` and `temp/issue1-zlp-stacks-20261127/`, including `rejected-64-zlp.txt`.
      - **Firmware-only scope, confirmed by the owner.** The device sees USB transactions and acknowledgements, not the driver's receive-buffer occupancy or URB boundaries. It cannot identify and replay data that Windows acknowledged and subsequently discarded without risking duplicate serial bytes. Fixed pacing and full-packet-plus-ZLP termination have both failed. No reliable transparent firmware-only remedy retaining full 64-byte data packets has been established; the validated default remains 63-byte short packets.
      - **Host-side possibilities are outside this fix.** A driver could use one-packet USB reads or preserve partial data when stopping its reader. Keeping application reads pending can reduce buffer pressure but does not repair the driver's cancellation handling. Static analysis of the installed driver also finds a per-device `RxBufferSize` registry value: accepted values exceed 16,384, round down to 1 KB and cap at 16 MiB; the continuous-reader request size is one quarter of that value. It therefore cannot configure 64-byte USB reads, and enlarging it only postpones saturation while enlarging the requests too. No registry or driver settings were changed. Analysis: `temp/issue1-usbser-RxBufferSize.txt`; the earlier successful-but-ineffective `SetupComm` experiment is separate from this registry setting.
  - **Selected transport fix and validation (0.49, restored in 0.51, 27 Nov 2026).** The 63-byte payload is the largest short packet for a 64-byte endpoint. It completes each host USB transfer without serial padding or deliberate delays, avoiding the observed partly filled-URB cancellation window. On 0.49, native tests **128/128**, ESP-IDF build/flash and **T12** pass. **L3-S with connected Wi-Fi, scans and ping, 600 s: 233.8 MB SourceBytes + 46.0 MB flux, 0 corrupt; 224 scans, 0 refused. Ordinary L3 with those loads, 600 s: 229.1 MB SourceBytes + 45.2 MB flux, 0 corrupt; 218 scans, 0 refused. Loaded L2, 1,800 s: 5,410 reads, 557.0 MB flux, 0 corrupt/timeouts, worst reply 38.0 ms; 630 scans, 0 refused.** Controller PID/early/duplicate, reload, FIFO-leftover, pipe-reset and guard-crossing counters remain zero, as does the pacing-gap count. Over **1.1 GB** is checked across these runs. A seeded A/B/B/A comparison (160 reads per setting) measures **451.6 kB/s versus 441.0 kB/s (+2.4%)** for full-64 / 1.25 ms pacing, with no errors. Setup AP was off, no AP client participated, and no other host or real GW was available. **0.51 removes the rejected 0.50 experiment and restores the same transport logic as 0.49**; 128/128 native tests, build/flash and a 60 s scan/ping countercheck with 1,000 ms reader pauses pass: **36 SourceBytes transfers (18.9 MB) + 36 flux reads (3.7 MB), 0 corrupt**. These checks validate the transport change on the tested Windows host. The stack captures identify its receive-buffer flow-control cancellation path; neither finding establishes every historic corruption's cause.
