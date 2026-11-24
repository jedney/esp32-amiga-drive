# CLAUDE.md – Retro Amiga Drive

## What this project is
A 3D-printed Commodore A1011-style external floppy drive built around an **ESP32-S3 N16R8**. The drive presents sets of Amiga disk images to **WinUAE** (Windows) and **Amiberry** (Linux/macOS) by emulating **one Greaseweazle floppy controller** over USB CDC, driven by the emulators' built-in **FloppyBridge** plugin. The BOOT button (GPIO0) cycles through a disk set. The product will select sets with an RFID tag in each printed disk, and play drive sounds.

## Git
- Repository: https://github.com/jedney/esp32-amiga-drive (**public**), branch `main`. One repository for the firmware, the 3D models (`hardware/`) and, later, the admin tool.
- Commit and push only when asked. Tag firmware releases `firmware-vX.Y`; tag other parts with their own prefix (e.g. `case-v1`).
- **Never commit commercial disk images** (e.g. the Deluxe Paint ADFs): `.gitignore` excludes `firmware/data/images/*` except `test_a/test_b.adf`, and all of `firmware/diskimages/`.
- Large binaries (STL, 3MF, STEP, ADF, …) go through Git LFS (`.gitattributes`).

## Sources of truth
- `docs/DESIGN.md`: the firmware as built.
- `docs/greaseweazle-protocol.md`: what FloppyBridge and the `gw` tools send, and the emulation decisions (§6).
- `docs/TEST_PLAN.md`: the checks to run on each build.
- If something in these is wrong or impossible, stop and explain rather than silently changing the design.
- **Fidelity policy:** emulate Greaseweazle exactly. Deviate only where there is no compatibility risk and a performance or robustness gain. List every deviation in protocol doc §6.
  - The likely target is a **locked-down Amiberry** whose FloppyBridge settings may not be changeable. So the drive must work with FloppyBridge's defaults: COM-port auto-detect, cable Drive A, density Auto.

## Versioning
- `firmware/version.txt` holds the firmware version (`MAJOR.MINOR`). ESP-IDF reads it as `PROJECT_VER`; the boot banner and `status` show it.
- **Increment the minor version (0.1 → 0.2 → …) for every firmware build delivered to the board**, before building it, and say which version was flashed. 0.1 is the clean starting point (24 Nov 2026).

## Rules
- Keep `lib/` code free of Arduino and ESP-IDF dependencies, so it builds and tests under `env:native`. Hardware goes behind small interfaces (e.g. `gw::Transport`, `gw::Drive`, `gw::Platform`) that `main/` implements.
- Firmware modules go in `main/`. Their file names must not match a `lib/` header case-insensitively (Windows): `main/eventlog.h` would shadow `EventLog.h`, hence `main/drive_log.*` and `main/media.*`.
- Each `lib/` folder is also an ESP-IDF component: it has a `CMakeLists.txt` with `idf_component_register`, is listed in `EXTRA_COMPONENT_DIRS` in the top-level `CMakeLists.txt`, and is named in `REQUIRES` in `main/CMakeLists.txt`.
- Run the unit tests and `idf.py build` after every change; keep `docs/` and `README.md` in step with the code.

## Build, test, run
The ESP-IDF project is `firmware/`: run `idf.py`, `pio` and the tools from there. Paths below are relative to it.
- **Firmware (ESP-IDF 6.1):** run `idf.py` from **PowerShell** after loading the IDF environment. Git Bash doesn't work.
  ```
  . C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1
  cd firmware
  idf.py build
  idf.py -p COMx build flash monitor
  ```
  - `COMx` here is the **UART/COM** port.
  - VS Code: Ctrl+Shift+B.
  - Board settings are in `sdkconfig.defaults`; `idf.py menuconfig` for anything else.
- **Unit tests:** `pio test -e native`. If `pio` isn't on PATH, use `~/.platformio/penv/Scripts/pio.exe`.
- **LittleFS image:** `idf.py -p COMx spiffs-flash` builds `data/` into a LittleFS image and flashes it (about 3.5 minutes).
  - It is **not** part of `idf.py flash`, because it replaces everything stored on the drive.
  - It runs `littlefs-python` in `build/littlefs_venv`, made from **Python 3.13** (`py install 3.13`). littlefs-python has no wheel for Python 3.15, which is the IDF's Python here. See the top-level `CMakeLists.txt`.
  - Without a flashed image, the firmware formats the partition on first boot and uses its built-in disk list. It also creates writable `/images/test_a.adf` and `test_b.adf` from the built-in disks (console `seed force` restores them).
- **Disk sets:** the first set in the list is inserted at power-up. It is `dpaint` (`/images/dp5.2_1..4.adf`, from `data/images/`; local copies only, not in git).
  - `newdisk` + `gw write` copies an image in over USB without reflashing.
  - ADFs in `diskimages/` are linked into the firmware as `embedded:<name>` (naming rule in `main/CMakeLists.txt`).
- **Regenerate test media:** `python tools/make_test_media.py --header include/builtin_media.h --data data` (writes `testdisks/`, `include/builtin_media.h`, `data/disks.txt`).
- **Hardware checks:** you can't see the board, so ask the user for anything visual (the LED) or emulator-based. `gw` finds the drive without `--device` (Greaseweazle VID/PID); the emulator must be closed, as it holds the port.
  - `gw info`
  - `gw read --format amiga.amigados out.adf`

## Constraints
- **Platform:**
  - ESP-IDF 6.1 with **Arduino-ESP32 3.3.12 as a component**, TinyUSB 0.21.0 (`espressif/tinyusb`) and `joltwallet/littlefs`, pinned in `main/idf_component.yml`.
  - `components/arduino_tinyusb` is the glue that lets Arduino's USB classes use the registry TinyUSB.
  - Arduino-ESP32 3.3.12's `USBMSCFS.cpp` needs a one-line fix for IDF 6.1; `firmware/CMakeLists.txt` applies it to the downloaded copy at configure time (`managed_components/` isn't in git).
  - Don't change the board settings (`sdkconfig.defaults`, `partitions.csv`) unless needed.
- **USB:**
  - TinyUSB on the native port. `ARDUINO_USB_MODE=0` and `ARDUINO_USB_CDC_ON_BOOT=0` are set in the top-level `CMakeLists.txt`.
  - **One CDC interface only** (`sdkconfig.defaults`: CDC on with 4 KB FIFOs; MSC and HID off).
  - **No Arduino `USBCDC` object.** Its RX queue drops data when full and its `write()` needs DTR; a Greaseweazle needs neither. `main/gw_device.cpp` registers the CDC descriptor itself and uses TinyUSB's FIFOs directly. `tusb_config.h` sets `CFG_TUD_CDC_TX_OVERWRITABLE_IF_NOT_CONNECTED 0`.
  - TinyUSB truncates read/write lengths to 16 bits: keep each transport call ≤ 4 KB.
  - The top-level `CMakeLists.txt` renames TinyUSB's `tud_cdc_line_coding_cb` to `gwdev_tud_cdc_line_coding_cb` (Arduino owns the original), so every SET_LINE_CODING reaches the device: 10000 baud is Greaseweazle's "clear comms".
  - The ESP32-S3 allows at most 4 IN endpoints besides EP0, so don't add USB classes casually.
- **USB identity (approved 22 Nov 2026; revisit before any distribution, see protocol doc §6):**
  - VID:PID **1209:4D69** (Greaseweazle's own)
  - product string exactly **`Greaseweazle`**, also used as the CDC interface string
  - manufacturer `Retro Amiga Drive`
  - serial number `GW` + chip MAC.
- **Console:** stays on UART0 (`Serial0`, 115200).
- **Status LED:** WS2812 on **GPIO48**. Blue 1% = disk in, green 2% = reading, red 2% = writing, red 1% = writes not yet saved to flash, off = no disk. No hold time: it mirrors activity every loop pass (~2 ms).
- **Storage:**
  - Images are in onboard flash (LittleFS, 12.9 MB, partition `spiffs`).
  - **Never do file I/O while a USB command waits for it, or while holding the media lock.** LittleFS rewrites the rest of a file on a mid-file write (5–8 s for an 880 KB image), and FloppyBridge gives up after 2.2 s. Inserted images live in PSRAM; the `storage` task in `main/media.cpp` loads and saves them (protocol doc §6, "Write persistence").
- **Licences:**
  - Greaseweazle (`usb.py`, firmware): Unlicense. Fine to follow closely.
  - Adafruit_Floppy: MIT. Keep its notice if you copy code.
  - FloppyBridge and Amiberry code: MPL-2.0 / GPL. **Read it to understand behaviour, but do not copy it.**

## Reference sources (read-only, not part of the build)
Cloned into `reference/`, which is git-ignored:
```
git clone --depth 1 https://github.com/keirf/greaseweazle            reference/greaseweazle
git clone --depth 1 https://github.com/keirf/greaseweazle-firmware   reference/greaseweazle-firmware
git clone --depth 1 https://github.com/RobSmithDev/FloppyDriveBridge reference/FloppyDriveBridge
git clone --depth 1 https://github.com/adafruit/Adafruit_Floppy      reference/Adafruit_Floppy
git clone --depth 1 https://github.com/BlitterStudio/amiberry        reference/amiberry
```

## Layout
```
firmware/                                                the ESP-IDF project
  version.txt                                            firmware version
  CMakeLists.txt, sdkconfig.defaults, partitions.csv, dependencies.lock   (+ spiffs-flash target, Arduino patch)
  main/main.cpp (console), main/gw_device.*, main/media.* (disk sets, images, PSRAM write-back cache),
    main/button.*, main/drive_log.*, main/sound.* (hook), main/status_led.* (WS2812 on GPIO48)
  components/arduino_tinyusb/                            Arduino USB <-> registry TinyUSB glue
  lib/AmigaMfm/  lib/DiskSet/  lib/GwProtocol/  lib/EventLog/  lib/BuiltinMedia/
  include/builtin_media.h                                generated: built-in disks + default disk sets
  data/disks.txt, data/images/                           the LittleFS image (spiffs-flash)
  diskimages/*.adf                                       optional, linked in as embedded:<name> (not in git)
  testdisks/                                             reference TEST_A-D ADFs (generated)
  tools/make_test_media.py
  platformio.ini, test/test_*/                           host unit tests only
hardware/case/, hardware/floppy/                         printable models (STL, Git LFS)
docs/DESIGN.md  docs/greaseweazle-protocol.md  docs/TEST_PLAN.md
reference/                                               read-only clones (git-ignored)
```