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
| Units / cable | Any valid unit on either bus is our drive | A real GW would reach a missing drive on the other cable position. Being lenient removes a configuration trap; no host relies on an empty B. |
| No-disk `ReadFlux` (`max_index ≠ 0`) | Answer `NoIndex` immediately (GW waits 2 s) | GW's 2 s of silence desynchronises FB's 15 ms-timeout reader (§3.4). This is safer. |
| Mechanical timing | Honour `step_delay`, `motor_delay`, the watchdog and recalibration steps as GW does | Fidelity. It also gives the sound log real timing. Worst case is well under the host timeouts. |
| `ClearComms` (10000 baud), ZLP, delay struct, ack codes, termination rules, pin polarities | Exactly as GW | Fidelity. |
| WRPROT with no disk | Reports 0 (protected), like typical PC drives | Real-drive behaviour. |
| Write persistence | Image files are read whole into PSRAM on insert (~260 ms for 880 KB). WriteFlux updates that copy and replies at once. A storage task saves the changed span to the file 1.5 s after the last write, and on eject. While the file loads, the drive reports no disk and keeps Disk Change latched. | A real GW replies once the flux is on the disk. Waiting for LittleFS (5–8 s per save) breaks FB's 2.2 s timeout (§3.5). Measured: worst WriteFlux reply 563 ms while a save is running, ~140 ms otherwise. **Risk:** sectors written in the last ~1.5 s plus the save time (up to ~8 s) are lost on a power cut. LittleFS commits each save atomically, so the file is never half-updated. The status LED shows red until everything is saved; the console has `sync` and shows `unsaved sectors`. |
| Update / SwitchFwMode / TestMode / GetIndexTimes | `BadCommand` | Not applicable. `gw update` fails cleanly. |
| USB stack and descriptors (25 Nov 2026) | A port of GW's own USB stack (`core.c`, `config.c`, `cdc_acm.c`, `hw_dwc_otg.c`): the same non-composite CDC-ACM descriptors, endpoints, line-coding handling, the same packet pattern (whole packets; only the end of a reply or stream is short, or followed by a ZLP). Device release 1.00 as GW. | Fidelity; it replaced TinyUSB (§6.1). |
| USB serviced during mechanical delays | Control requests (e.g. SET_LINE_CODING) are answered and queued output keeps flowing while a seek, settle or motor spin-up runs. A real GW is busy-waiting then. | No host relies on control requests being delayed; answering promptly avoids control-transfer timeouts. |
| Clear comms frees a stuck IN transfer | On clear comms, data the controller is still holding for a host that went away (e.g. a closed port mid-stream) is discarded, the IN endpoint is disabled and its FIFO flushed. Input the host sends after the clear-comms is kept. | Robustness: otherwise the stale data would be the first thing the next session reads. |
| Bus reset | As GW's `floppy_reset()`: a comms reset that also stops the motors and deselects. | Fidelity. |
| Host stalls (25 Nov 2026) | If the host takes no output (a reply or stream) for 3 s, or sends none of a WriteFlux's or SinkBytes' data for 3 s, the drive drops that output (or abandons the write: nothing reaches the disk), logs ABANDONED and waits for a command. GW waits forever. | FloppyBridge gives up after 2.2 s and never sends clear comms, so after an emulator quits mid-read or mid-write a real GW (and our drive before this) hands the next session a stale stream or swallows its first command. Measured: an emulator quitting mid-read/mid-write and reopening 4 s later now gets a clean GetInfo; within 1 s it still sees stale data, as with GW. No host pauses 3 s inside a stream. |
| CLEAR_FEATURE(ENDPOINT_HALT), GET_STATUS(interface/endpoint) | Answered: CLEAR_FEATURE clears any STALL and restarts the endpoint's data toggle at DATA0; GET_STATUS returns zero. GW STALLs both. | A host "resetting the pipe" after an error then stays in step with the device instead of getting a STALL. No host relies on the STALL. |
| DTR (SET_CONTROL_LINE_STATE) | Recorded, no effect on the protocol (as GW). Shown on the console and (later) the web UI as "emulator connected": DTR raised and a command within the last 5 s. | FloppyBridge and `gw` raise DTR while the port is open; Windows drops it on close (measured), but FloppyBridge on Linux/macOS clears `HUPCL`, so DTR stays raised after it closes: hence the activity check. |

### 6.1 USB stack: why TinyUSB was replaced, and what was found (25 Nov 2026)
- **Trigger.** `tools/latency_probe.py`, written to measure USB reply latency, saw firmware 0.1 (TinyUSB 0.21 through Arduino-ESP32) ACK a ReadFlux and then send nothing, until reset. Separately, and reproducibly: a host that closed the port mid-stream and then sent clear comms left the drive deaf, because TinyUSB's `tud_cdc_n_write_clear()` empties the FIFO that an in-flight transfer is still reading, so the IN endpoint stays claimed for good.
- **Decision (project owner).** Port the Greaseweazle firmware's own USB stack (`lib/GwUsb`, `main/usb_dwc2.*`), polled by the protocol task alone.
- **Faults found and fixed while bringing it up** (firmware 0.2–0.14):
  1. **FIFO size.** Sizing the FIFOs for 256 words without reprogramming `GDFIFOCFG` overran the 200 words the controller reports (`GHWCFG3`): the bulk IN endpoint wedged on the first multi-packet transfer.
  2. **Interleaved FIFO access.** The interrupt handler (masking itself in `GAHBCFG`) and the console's register dump could touch the controller in the middle of a FIFO packet. Symptoms, a few times an hour under back-to-back reads: a whole packet left in the FIFO while the host was NAKed, words left over after a "complete" transfer, a zero byte in the middle of a flux stream. Fixed by atomic FIFO access and by keeping every controller access in the protocol task.
  3. **Mid-stream flushes.** The protocol flushed the link whenever its 2 KB buffer drained, which put short packets in the middle of streams. Real GW never does; now only the end of a reply or stream is flushed.
- **A test artefact.** The first probe changed pyserial's `timeout` before every read. On Windows that calls `SetCommState`, so `usbser` sent SET_LINE_CODING and SET_CONTROL_LINE_STATE to the drive hundreds of times per stream. With that flood, Windows sometimes held a completed read for exactly 60 s, although the drive had delivered every byte. No real host does this; the probe now sets its timeouts once. Some of the 0.1 stalls were probably this artefact, so not every 0.1 failure can be blamed on TinyUSB; the clear-comms deafness was real.
- **Result (0.14 and 0.16):** 15 minutes of back-to-back FloppyBridge-style reads, 2,596 reads, 327 MB, no timeout, no corrupt stream (every revolution exactly 4,800,000 ticks), worst reply 31.9 ms; T2–T9 pass.
- **Multi-packet IN transfers (0.18–0.19).** Loading up to 6 packets per transfer made streams about 37 % faster (640 KB/s against 475 KB/s) and passed a 15-minute soak on 0.18. On 0.19 the next soak lost one 64-byte packet in 397 MB: one revolution came up exactly 6,144 ticks (64 gap bytes of 96 ticks) short, although the controller reported the packet sent and nothing was reloaded or flushed. Firmware 0.20 is back to one packet per transfer, as GW (`MULTI_PACKET` in `main/usb_dwc2.cpp` switches it). 475 KB/s is about twice what FloppyBridge needs to keep up with a real drive.
- **Packets lost while the drive scans for Wi-Fi networks (0.29–0.36, 26 Nov 2026): OPEN, cause not found.**
  - **Symptom:** with the drive connected to a home network and scanning, L1 streams now and then lack whole 64-byte packets. Dumped streams (`latency_probe.py --dump`) were short by exactly 64, 128 (two consecutive) or 512 (eight consecutive) flux bytes, ending on a packet boundary, with everything else identical. This is the 0.19 signature.
  - **What the drive sees:** every packet acknowledged, no reload, no leftovers, no IN timeout condition, and no CLEAR_FEATURE(ENDPOINT_HALT) from the host (counted from 0.36, `usb`). The stream generator reads the clock only once per read, so the bytes are lost in transport.
  - **Not triggered by:** ping traffic to the drive (39 MB, 0); a flood of UART console output (412 KB, 0); the PC's second USB Wi-Fi adapter scanning on the same xHCI root hub (with drive scans, 197 MB, 0).
  - **Rates:** 0.29–0.31: 1–4 per 100 s while scanning. 0.34 (FIFO loops in IRAM): 0 in 50 scans, then 1 in 230. 0.35 (enable and fill in one IRAM critical section): **34 in 1,800 s (623 scans)**, most of them after the first 1,000 s. 0.36 (0.35 plus a diagnostic counter only): **0 in 1,800 s (612 scans, 587 MB)**. So either something in the environment varies, or it is a timing race whose odds depend on code layout.
  - **Kept as hardening:** the FIFO loops, the endpoint enable and the fill run from IRAM in one critical section (`start_in()`, `read_packet()`); GW's register order is unchanged. Its effect is not proven.
  - **Tried and dropped (0.32–0.33):** enabling the endpoint with NAK set and clearing NAK after the fill. On EP0 it stopped enumeration; on the bulk endpoint no reply was ever sent.
  - **Next steps:** long L2-W soaks to measure the rate on 0.36; a USB protocol analyser, or a second host PC, to see whether the packet leaves the drive; a test with the antenna away from the USB cable (radio coupling into USB).
