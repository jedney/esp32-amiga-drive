# Retro Amiga Drive – Test plan

The checks to run on each firmware build. Commands and paths are relative to `firmware/`: run `idf.py`, `pio` and the tools from there.

**Version 0.1 (24 Nov 2026):** T1–T9 passed on 0.1. T10 (LED by eye) and T11 (WinUAE install) passed on the same drive code the day before it was versioned.

## 1. Hardware

| Item | Notes |
|---|---|
| ESP32-S3-WROOM-1 N16R8 board (ePartners ST8002, DevKitC-1 style) | Both USB ports are used. The BOOT button (GPIO0) changes disks; the WS2812 LED on GPIO48 shows the drive state. |
| PC with ESP-IDF 6.1 and an Amiga emulator | See sections 2 and 4 |
| 2 × USB cables | Native "USB" port → emulator PC (it appears as a Greaseweazle). "UART" port → serial console (the same PC is fine). |

## 2. Build and flash

1. Install **ESP-IDF 6.1** (`eim install -i v6.1`, or the Espressif IDF VS Code extension). Open a **PowerShell** with the IDF environment loaded (`. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1`). Git Bash doesn't work for `idf.py`.
2. First time only: `idf.py set-target esp32s3`. The first build downloads Arduino-ESP32 3.3.12, TinyUSB 0.21.0 and LittleFS from the component registry.
3. Clone with Git LFS installed (`git lfs install` once per machine), then `cd firmware`. Plug the board's **UART/COM** port into the PC and run `idf.py -p COMx build flash monitor` (VS Code: Ctrl+Shift+B).
4. **Disk images:** `idf.py -p COMx spiffs-flash` writes `data/` (`disks.txt` and `images/`) to the drive's flash.
   - It needs Python 3.13 (see README) and takes about 3.5 minutes.
   - It **replaces everything stored on the drive**, including disks the Amiga has written to. `idf.py flash` leaves them alone.
5. In the monitor, type `help`. `status` shows the firmware version.

The board settings (16 MB QIO flash, octal PSRAM, TinyUSB, console on UART, `partitions.csv`) are in `sdkconfig.defaults`. If flashing doesn't start, hold BOOT, tap RESET, then release BOOT.

**Unit tests (no board needed):** `pio test -e native`, or the task *Unit tests (native)*. It needs PlatformIO and a host C++ compiler (on Windows, MinGW-w64 or WSL). The tests cover:
- the MFM/flux track engine and the AmigaDOS directory reader
- disk sets, the disk changer and the button
- the Greaseweazle protocol, including FloppyBridge's command sequences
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
