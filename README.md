# esp32-amiga-drive

A 3D-printed, A1011-style external floppy drive for Amiga emulators. The product will select disks with an RFID tag in each printed disk, and play drive sounds; this firmware is the starting point for it.

**Firmware version: see `firmware/version.txt`** (0.1 is the first). An ESP32-S3 presents itself as a **Greaseweazle** USB floppy controller. WinUAE and Amiberry reach it through their built-in **FloppyBridge** plugin, so the Amiga sees an ordinary floppy drive, with real disk changes. Deluxe Paint V installs from the drive's four disks, changing disks with the BOOT button.

- Design: [docs/DESIGN.md](docs/DESIGN.md)
- Protocol findings and emulation decisions: [docs/greaseweazle-protocol.md](docs/greaseweazle-protocol.md)
- Tests: [docs/TEST_PLAN.md](docs/TEST_PLAN.md)

**Target:** ESP32-S3-WROOM-1 N16R8 on an ePartners ST8002 (DevKitC-1 style, two USB-C ports: UART and native USB).

## Quick start
1. Install **Git LFS** (`git lfs install`, once per machine; the 3D models and test disks are stored with it), then clone: `git clone https://github.com/jedney/esp32-amiga-drive.git`.
2. Install **ESP-IDF 6.1** (`eim install -i v6.1`, or the VS Code *Espressif IDF* extension). Open a **PowerShell** with the IDF environment loaded (`. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1`). Git Bash doesn't work for `idf.py`.
3. `cd firmware` (all firmware commands run there). First time only: `idf.py set-target esp32s3`. The component manager fetches **Arduino-ESP32 3.3.12**, **TinyUSB 0.21.0** and `joltwallet/littlefs`.
4. Connect the board's **UART/COM** port and run `idf.py -p COMx build flash monitor` (VS Code: Ctrl+Shift+B).
5. **Disk images**, once: `idf.py -p COMx spiffs-flash`.
   - This writes `data/` (`disks.txt` and `images/`) to the drive's flash. It needs **Python 3.13** (`py install 3.13`; see Notes) and takes about 3.5 minutes.
   - The `dpaint` set's Deluxe Paint images are commercial software, so they aren't in the repository. Add your own copies as `data/images/dp5.2_1..4.adf`, or change `data/disks.txt`.
   - It replaces everything stored on the drive, so `idf.py flash` doesn't do it.
6. Connect the native **USB** port to the emulator PC. It appears as a Greaseweazle serial port (VID:PID 1209:4D69).
7. **WinUAE** (or Amiga Forever): DF0 → Configure FloppyBridge → **Greaseweazle**. Leave FloppyBridge's defaults: COM port auto-detect, Drive A, density Auto. **Amiberry** has FloppyBridge built in.
8. The first disk set in `disks.txt` (`dpaint`) is inserted at power-up. Press **BOOT** for the next disk.

## Using the drive
**Disk sets.** Each line of `/disks.txt` is a set of up to 10 disks:
```
dpaint,/images/dp5.2_1.adf,/images/dp5.2_2.adf,/images/dp5.2_3.adf,/images/dp5.2_4.adf
gamea,builtin:test_a.adf
```
Paths:
- `/images/<file>`: a file in the drive's flash, from `data/images/`. Writable unless prefixed `!`.
- `builtin:<name>`: the test disks TEST_A–D, compiled into the firmware. Always write-protected.
- `embedded:<name>`: an ADF from `diskimages/`, linked into the firmware. Always write-protected.

Only plain `.adf` files are supported: 880 KB (DD) or 1.76 MB (HD). Disks are stored as AmigaDOS sectors.

**BOOT button (GPIO0):**
- Press: eject the disk, wait 1.5 s with the drive empty so the Amiga notices, then insert the next disk of the set. It wraps from the last disk back to the first.
- Hold for 1.5 s: remove the disk.

**Status LED (WS2812 on GPIO48):**

| LED | Meaning |
|---|---|
| Blue (dim) | Disk in, idle |
| Green | Reading |
| Red | Writing |
| Red (dim) | Changes not yet saved to flash: don't unplug |
| Off | No disk |

**Console** (UART port, 115200 baud). Type `help` for the full list.

| Command | What it does |
|---|---|
| `insert <set>` | Eject any disk and insert disk 1 of the set |
| `next` / `remove` | Same as pressing / holding BOOT |
| `status` | Firmware version, set, disk k/N, cylinder, head, motor, disk change, write protect, unsaved sectors |
| `disks` / `adf` | List the sets / show the inserted disk's volume name and root directory |
| `opt trace on\|off\|all` | Print each drive operation (`[evt]` lines) |
| `opt gap <ms>`, `opt wp on\|off`, `opt jitter on\|off` | Eject gap, force write protection, add read jitter |
| `stats`, `sync` | Drive counters / save written sectors to flash now |
| `newdisk <path>`, `seed [force]` | Create an empty image file / restore the writable TEST_A and TEST_B |

**Adding disks:**
- Put `.adf` files in `data/images/`, list them in `data/disks.txt`, and run `spiffs-flash`. `tools/make_test_media.py` regenerates `data/disks.txt`, so add new sets to its `DISKS_TXT` list too.
- **Without wiping the drive:** run `newdisk /images/<name>.adf`, insert a set that lists it, and copy the image in with the Greaseweazle tools: `gw write --format amiga.amigados <name>.adf`.

## Project layout
| Path | What |
|---|---|
| `firmware/` | The ESP-IDF project. Run `idf.py`, `pio` and the tools from here. |
| `firmware/version.txt` | Firmware version (read by ESP-IDF; shown by the banner and `status`) |
| `firmware/CMakeLists.txt`, `sdkconfig.defaults`, `partitions.csv`, `dependencies.lock` | N16R8 flash/PSRAM, TinyUSB, 3 MB app + 12.9 MB LittleFS, the `spiffs-flash` image target, pinned component versions |
| `firmware/main/` | Firmware: `gw_device.*` (Greaseweazle device on USB), `media.*` (disk sets, images, PSRAM write-back cache), `button.*`, `status_led.*`, `drive_log.*` (event log), `sound.*` (sound hook), `main.cpp` (console). `idf_component.yml` pins the dependencies. |
| `firmware/lib/` | Plain C++ libraries, unit-tested on the PC: `GwProtocol` (the Greaseweazle protocol), `AmigaMfm` (MFM tracks, PLL, flux codec, AmigaDOS directory reader), `DiskSet` (disk sets, changer, button), `EventLog`, `BuiltinMedia` |
| `firmware/include/builtin_media.h` | Test disks TEST_A–D compiled into the firmware (generated) |
| `firmware/components/arduino_tinyusb/` | Glue that lets Arduino's USB library use the registry TinyUSB |
| `firmware/data/` | What `spiffs-flash` puts on the drive: `disks.txt`, `images/` |
| `firmware/diskimages/` | Optional ADFs linked into the firmware as `embedded:<name>` |
| `firmware/testdisks/` | Reference copies of TEST_A–D |
| `firmware/platformio.ini`, `firmware/test/` | Host unit tests only: `pio test -e native` |
| `firmware/tools/make_test_media.py` | Regenerates the test disks, `builtin_media.h` and `data/disks.txt` |
| `hardware/case/`, `hardware/floppy/` | A1011 reference model at 1:1, and the printed floppy disk parts (STL, via Git LFS) |
| `docs/` | Design, protocol findings, test plan |
## Notes
- **Versions:** ESP-IDF 6.1.0, Arduino-ESP32 3.3.12 as a component, TinyUSB 0.21.0 from the component registry. Arduino-ESP32 normally vendors TinyUSB; here `components/arduino_tinyusb` is a thin replacement that wraps `espressif/tinyusb`.
- **USB identity:** the drive uses Greaseweazle's own VID:PID and the product string `Greaseweazle`, so FloppyBridge's auto-detect finds it with no configuration. Revisit this before any distribution (protocol doc §6).
- **Writes:** inserted images are held in PSRAM. Changes are saved to flash 1.5 s after the Amiga stops writing (a save takes 2–8 s), because writing to flash directly is too slow for FloppyBridge's 2.2 s timeout. A power cut while the LED is dim red loses those changes; the image file itself is never left half-written.
- **LittleFS image:** `spiffs-flash` uses `littlefs-python` at the version `joltwallet/littlefs` pins. That package has no Windows wheel for Python 3.15, which is the IDF's Python here. So the build runs it in `build/littlefs_venv`, made from Python 3.13 (`py install 3.13`, or pass `-DLITTLEFS_PYTHON=<python>`).
- **Local fixes needed on this stack:**
  - Arduino-ESP32 3.3.12's `USBMSCFS.cpp` predates IDF 6.1's `esp_vfs_fat_register(conf, &fs)` signature, and Arduino's USB library always compiles it. `firmware/CMakeLists.txt` patches the downloaded copy automatically at configure time; it becomes a no-op once an Arduino-ESP32 release fixes it.
  - Arduino compiles its USB host classes, so `tusb_config.h` keeps host mode on, and the top-level `CMakeLists.txt` adds the TinyUSB host sources that `espressif/tinyusb` does not build.
  - TinyUSB's `tud_cdc_line_coding_cb` is renamed in the top-level `CMakeLists.txt` so the drive sees Greaseweazle's 10000-baud "clear comms" signal.
- **USB ports:** the native port runs the Greaseweazle device (one CDC serial interface). Flashing and the console use the UART port.
