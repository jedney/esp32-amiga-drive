# Retro Amiga Drive – Test plan

The checks to run on each firmware build. Commands and paths are relative to `firmware/`: run `idf.py`, `pio` and the tools from there.

**Latest: version 0.22 (25 Nov 2026):** SD card moved to the SPI2 IO_MUX pins (CS 10, MOSI 11, SCK 12, MISO 13); boots, USB enumerates. 0.21: the pin allocation (`main/pins.h`) and idle levels, L1 passes. 0.20: T1–T9, T12, L1 and L2 pass (see §6). T10, T11 and T13 need the user (LED, WinUAE) and haven't been repeated since 0.1.

## 1. Hardware

| Item | Notes |
|---|---|
| ESP32-S3-WROOM-1 N16R8 board (ePartners ST8002, DevKitC-1 style) | Both USB ports are used. The BOOT button (GPIO0) changes disks; the WS2812 LED on GPIO48 shows the drive state. |
| PC with ESP-IDF 6.1 and an Amiga emulator | See sections 2 and 4 |
| 2 × USB cables | Native "USB" port → emulator PC (it appears as a Greaseweazle). "UART" port → serial console (the same PC is fine). |

## 2. Build and flash

1. Install **ESP-IDF 6.1** (`eim install -i v6.1`, or the Espressif IDF VS Code extension). Open a **PowerShell** with the IDF environment loaded (`. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1`). Git Bash doesn't work for `idf.py`.
2. First time only: `idf.py set-target esp32s3`. The first build downloads `littlefs` and `led_strip` from the component registry.
3. Clone with Git LFS installed (`git lfs install` once per machine), then `cd firmware`. Plug the board's **UART/COM** port into the PC and run `idf.py -p COMx build flash monitor` (VS Code: Ctrl+Shift+B).
4. **Disk images:** `idf.py -p COMx spiffs-flash` writes `data/` (`disks.txt` and `images/`) to the drive's flash.
   - It needs Python 3.13 (see README) and takes about 3.5 minutes.
   - It **replaces everything stored on the drive**, including disks the Amiga has written to. `idf.py flash` leaves them alone.
5. In the monitor, type `help`. `status` shows the firmware version.

The board settings (16 MB QIO flash, octal PSRAM, console on UART, `partitions.csv`) are in `sdkconfig.defaults`. If flashing doesn't start, hold BOOT, tap RESET, then release BOOT.

**Unit tests (no board needed):** `pio test -e native`, or the task *Unit tests (native)*. It needs PlatformIO and a host C++ compiler (on Windows, MinGW-w64 or WSL). The tests cover:
- the MFM/flux track engine and the AmigaDOS directory reader
- disk sets, the disk changer and the button
- the Greaseweazle protocol, including FloppyBridge's command sequences
- the USB stack: enumeration, descriptors, line coding and clear comms, packet framing and ZLPs
- the event log
- the built-in test disks

## 3. Test media

With `data/` flashed, `disks` lists:

| Set | Disks | Notes |
|---|---|---|
| `dpaint` | Deluxe Paint 5.2, disks 1–4 (`data/images/dp5.2_1..4.adf`) | Writable. **Inserted at power-up** (the first set). Commercial software, so not in the repository: add your own copies before `spiffs-flash`, or the drive starts empty. |
| `gamea`, `gameb` | TEST_A / TEST_B | Built into the firmware: always write-protected |
| `twodisk`, `fourdisk` | TEST_C–D, TEST_A–D | Built in, for BOOT-button cycling |
| `filea`, `savetest` | Writable TEST_A / TEST_B in flash | `seed force` restores them |

- TEST_A–D are blank OFS disks, each holding a `README` saying which disk it is. Reference copies are in `testdisks/`.
- `tools/make_test_media.py` (task *Generate test media*) regenerates `testdisks/`, `include/builtin_media.h` and `data/disks.txt`. Add new sets to its `DISKS_TXT` list, or the next run drops them from `data/disks.txt`.

## 4. Host tools

**Greaseweazle host tools (`gw`):**
- Windows builds are on the [Greaseweazle releases page](https://github.com/keirf/greaseweazle/releases); they aren't on PyPI.
- They can also run from source (`src/greaseweazle` in a Python venv with `crcmod bitarray pyserial requests`). Add an `__init__.py` defining `__version__`, and set `GW_OPT=n` to use the pure-Python decoder: the C extension needs MSVC.
- The drive has Greaseweazle's own VID:PID, so `gw` finds it without `--device`. **Close the emulator first:** it holds the port while running.

**USB latency probe (L1, L2):** `tools/latency_probe.py` needs only Python with `pyserial` (e.g. `py -V:3.13 -m venv .venv`, then `.venv\Scripts\pip install pyserial`). It finds the drive by VID:PID; `--port` overrides. Close the emulator first.

**Emulators:**
- **WinUAE** (or Amiga Forever, which is WinUAE-based): DF0 → Configure FloppyBridge → **Greaseweazle**. Leave FloppyBridge's defaults: COM port auto-detect, cable Drive A, density Auto.
- **Amiberry** has FloppyBridge built in.

## 5. Tests

| # | Test | Pass when |
|---|---|---|
| T1 | Unit tests: `pio test -e native` | All pass |
| T2 | `gw info` (no `--device`) | Finds the drive: Greaseweazle V4.1, firmware 1.8, sample frequency 24 MHz, Full Speed |
| T3 | `insert gamea`; `gw read --format amiga.amigados a.adf` | 1760/1760 sectors; `a.adf` is byte-identical to `testdisks/test_a.adf` |
| T4 | `opt jitter on`; repeat T3; `opt jitter off` | Still byte-identical |
| T5 | `insert savetest`; `gw write --format amiga.amigados testdisks/test_c.adf`; then `gw read` | The read-back equals `test_c.adf`. With `opt trace on`, WRITEFLUX lines list only the sectors that differ (cyl 40 head 0, sectors 0 and 3). |
| T6 | After T5: `adf`; `sync`; reboot the ESP; `insert savetest`; `adf` | Volume `TEST_C` before and after the reboot. Restore with `remove`, `seed force`. |
| T7 | `remove`; `gw read` | Fails at once with "No Index" |
| T8 | `insert gamea`; `gw write` any ADF | "Disk is Write Protected" |
| T9 | After `spiffs-flash`, reset the ESP | `status`: disk sets from `/disks.txt`; `dpaint` 1/4 inserted; `adf` shows volume `DPaintV_Install` |
| T10 | Status LED during T3, T5 and T7 | Blue 1% with a disk in, green 2% while reading, red 2% while writing, red 1% until saved, off with no disk |
| T11 | WinUAE + FloppyBridge with `dpaint` inserted: run the Deluxe Paint V installer, pressing BOOT whenever it asks for the next disk | Each disk is recognised and the install completes |
| T12 | Host quits mid-stream: `insert savetest`, then `tools/host_quit_test.py` (emulator closed) | Both cases CLEAN: after a session quits mid-read and mid-write and the port is opened again 4 s later without clear comms (as FloppyBridge does), GetInfo gets exactly its 34-byte reply. `stats` counts the abandoned output. |
| T13 | Host presence: with WinUAE (FloppyBridge) running, then closed | `status` shows `host: emulator connected (DTR on)` while it runs, `no emulator` within 5 s of closing it |
| L1 | USB reply latency: `insert gamea`, then `tools/latency_probe.py --mode mixed --seconds 60` (emulator closed) | Worst *reply* below 250 ms; no timeout; no corrupt stream. Reply figures are every command's reply time except Seek and ReadFlux, plus `Seek.overhead` (reply minus the step delays), `ReadFlux.ack` and `ReadFlux.gap` (longest silence inside a stream). FloppyBridge gives up after 2.2 s, and on ~150 ms of silence in a stream. Compare with the baseline below: no more than 10 % worse. |
| L2 | USB soak: as L1 for 900 s | No timeout, no corrupt stream (every revolution in every stream exactly 4,800,000 ticks), worst reply below 250 ms; console `usb` afterwards shows 0 reloads and 0 leftovers |

**L1 baseline (firmware 0.14, 25 Nov 2026; new USB stack, old partition table):** 175 reads, 21.8 MB in 60 s. Mean / max reply: GetInfo 0.2 / 0.7 ms, Head 0.2 / 0.6 ms, GetFluxStatus 0.2 / 0.4 ms, Seek overhead 0.6 / 1.3 ms, ReadFlux ACK 27.1 / 28.2 ms, stream gap 9.1 / 20.2 ms. Worst reply 28.2 ms. A 125 KB ReadFlux takes 257 ms (≈ 490 KB/s). No baseline exists for 0.1: its USB link stalled under this test (protocol doc §6.1).

## 6. Results

| Version | Date | Results |
|---|---|---|
| 0.1 | 24 Nov 2026 | T1–T9 pass. L1 not possible: the USB link stalled under back-to-back reads (protocol doc §6.1). |
| 0.2–0.13 | 25 Nov 2026 | Bring-up of the ported Greaseweazle USB stack; see protocol doc §6.1. T3 passes from 0.6 on. |
| 0.14 | 25 Nov 2026 | T1–T8 pass. L1 baseline (above). L2: 900 s, 2,596 reads, 327 MB, 0 timeouts, 0 corrupt streams, worst reply 31.9 ms, 0 reloads, 0 leftovers. |
| 0.16 | 25 Nov 2026 | New partition table (two 3 MB app slots, 9.9 MB LittleFS) and network-ready `sdkconfig`. T1–T9 pass (T9 after `spiffs-flash`, 207 s). L1: 171 reads, worst reply 28.2 ms (baseline 28.2 ms), 0 timeouts, 0 corrupt streams. |
| 0.17 | 25 Nov 2026 | Host-stall timeout, motor stop on bus reset, CLEAR_FEATURE(ENDPOINT_HALT), DTR / "emulator connected". T12 (by hand): clean after quitting mid-read and mid-write; reopened within 1 s still sees stale data, as expected. |
| 0.18 | 25 Nov 2026 | Multi-packet IN transfers: T3 pass; L1 worst reply 25.7 ms; L2 900 s: 3,204 reads, 396 MB, 0 corrupt. |
| 0.19 | 25 Nov 2026 | Arduino-ESP32 removed (plain ESP-IDF, IPv6 off). T2–T9 pass, L1 worst reply 26.1 ms. L2 900 s: **1 corrupt stream** in 3,209 reads (one 64-byte packet lost) → multi-packet switched off. |
| 0.20 | 25 Nov 2026 | One packet per transfer again. T12 pass (tool). L2 1,800 s: 5,182 reads, 651 MB, 0 timeouts, 0 corrupt streams, worst reply 41.2 ms. Image 401 KB. |
| 0.21 | 25 Nov 2026 | Pin allocation in `main/pins.h`; amp SD and RC522 RST held low, SD and RC522 chip selects high at boot. Boot and `status` fine. L1 60 s: 195 reads, worst reply 36.0 ms, 0 timeouts, 0 corrupt streams. |
| 0.22 | 25 Nov 2026 | SD card pins moved to the SPI2 IO_MUX pins (CS 10, MOSI 11, SCK 12, MISO 13); CS held high on GPIO10. Boot, `status` and USB enumeration fine; unit tests 87/87. |
