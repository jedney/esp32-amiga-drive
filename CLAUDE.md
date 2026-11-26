# CLAUDE.md – Retro Amiga Drive

## What this project is
A 3D-printed Commodore A1011-style external floppy drive built around an **ESP32-S3 N16R8**. The drive presents sets of Amiga disk images to **WinUAE** (Windows) and **Amiberry** (Linux/macOS) by emulating **one Greaseweazle floppy controller** over USB CDC, driven by the emulators' built-in **FloppyBridge** plugin. The BOOT button (GPIO0) cycles through a disk set (press: next disk; hold 1.5 s: remove; hold 10 s: setup network on; held during reset: ROM bootloader). The product will select sets with an RFID tag in each printed disk, and play drive sounds.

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
- Keep `lib/` code free of ESP-IDF dependencies, so it builds and tests under `env:native`. Hardware goes behind small interfaces (e.g. `gw::Transport`, `gw::Drive`, `gw::Platform`) that `main/` implements.
- Firmware modules go in `main/`, in plain ESP-IDF (no Arduino): `app.h` gives `millis()`, `delay()`, `CONSOLE` (the UART console) and string helpers; use `std::string`, POSIX/stdio on the storage VFS, and ESP-IDF drivers. Their file names must not match a `lib/` header case-insensitively (Windows): `main/eventlog.h` would shadow `EventLog.h`, hence `main/drive_log.*` and `main/media.*`.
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
- **USB latency probe:** `tools/latency_probe.py --mode mixed --seconds 60` (Python 3.13 venv with `pyserial`; finds the drive by VID:PID). Worst reply must stay under 250 ms (FloppyBridge gives up at 2.2 s), with no timeout and no corrupt stream. Run it after any change that adds work on the device. Never let a test host change serial settings mid-run: on Windows each pyserial `timeout` change sends SET_LINE_CODING to the drive.

## Constraints
- **Platform:**
  - **Plain ESP-IDF 6.1** (Arduino-ESP32 was removed in firmware 0.19). Registry components, pinned in `main/idf_component.yml`: `joltwallet/littlefs`, `espressif/led_strip`, `espressif/mdns` and `bblanchon/arduinojson` (ArduinoJson 7, used by `lib/Settings`; the native tests get it through `platformio.ini` `lib_deps`). Add a component only when it earns its place: each one is code, build time and attack surface (Arduino's dependencies were what blocked IPv6-off).
  - Don't change the board settings (`sdkconfig.defaults`, `partitions.csv`) unless needed.
- **USB:**
  - The native port runs our port of **Greaseweazle's own USB stack**: `lib/GwUsb` (device core, descriptors, CDC-ACM requests, byte-stream link; host-tested) and `main/usb_dwc2.*` (the ESP32-S3's DWC2 controller). Descriptors as a real Greaseweazle: one non-composite CDC-ACM function, endpoints 0x81, 0x02, 0x83, 64 bytes, Full Speed.
  - **Only the protocol task (`gw`, core 0) touches USB.** It polls the controller; the interrupt only wakes it (and masks itself). Never call `lib/GwUsb` or `main/usb_dwc2.*` from another task: that is the kind of cross-core race this design exists to avoid.
  - **The DWC2 FIFO RAM is 200 words** (`GHWCFG3`), not 256: the top 56 lines are reserved for endpoint information. Size FIFOs from `GHWCFG3`; going past the end wedges the IN endpoint (protocol doc §6.1).
  - **FIFO access is atomic:** a packet goes into a TX FIFO, or out of the RX FIFO, inside a critical section, and nothing else may touch the controller meanwhile (the interrupt handler masks itself at the CPU, never in a USB register). Breaking this corrupted streams now and then.
  - **The FIFO code runs from IRAM** (`read_packet`, `start_in`: `IRAM_ATTR`, no library calls inside, enable and fill in one critical section).
  - **Open issue:** while the drive scans for Wi-Fi networks, whole bulk IN packets are sometimes lost with no sign on the drive (protocol doc §6.1). Any change to the USB driver must pass L2 **with Wi-Fi connected and scanning** (`wifi scantest <s>`; TEST_PLAN L2-W). Keep `--dump` on and analyse the holes.
  - One 64-byte packet per bulk IN transfer, as Greaseweazle; only the end of a reply or stream is flushed (short packet or ZLP). Multi-packet transfers (`MULTI_PACKET` in `usb_dwc2.cpp`) are ~37 % faster but lost one packet in 397 MB in a soak: keep them off until that is understood. Every USB change must pass L2 (the soak checks every stream's integrity).
  - **Host-stall timeout (3 s):** output the host never takes is dropped, and a WriteFlux/SinkBytes whose data stops is abandoned, so the next session starts clean without clear comms (FloppyBridge never sends one). A USB bus reset also stops the motors and deselects, as Greaseweazle.
  - DTR is tracked (no effect on the protocol): `gwdev::emulatorConnected()` = DTR raised and a command within 5 s. Console `status` shows it; the web UI will show "Emulator Connected".
  - Greaseweazle's "clear comms" (SET_LINE_CODING to 10000 baud) is handled in `lib/GwUsb`; the link holds further input until the protocol has reset.
  - The ESP32-S3 allows at most 4 IN endpoints besides EP0, so don't add USB functions casually.
  - Console `usb` dumps the link, protocol and controller state.
- **USB identity (approved 22 Nov 2026; revisit before any distribution, see protocol doc §6):**
  - VID:PID **1209:4D69** (Greaseweazle's own)
  - product string exactly **`Greaseweazle`** (no interface string: the device isn't composite, so Windows shows the product string)
  - manufacturer `Retro Amiga Drive`
  - serial number `GW` + chip MAC; device release 1.00, as Greaseweazle.
- **Network** (`main/net.*`, DESIGN §11):
  - **IPv4 only** (`CONFIG_LWIP_IPV6=n`). Wi-Fi, lwIP, mDNS, the `net` task and the captive DNS run on core 1. ESP-IDF's default event loop runs on core 0, so event handlers only queue the event for the `net` task.
  - **Setup network** (until the drive joins your Wi-Fi, after a failed join, or BOOT held 10 s): SSID `AmigaRetroDrive`, password `amigaretrodrive`, the drive at **1.2.3.4/24**, DHCP leases .10–.60, DNS and DHCP option 114 pointing at 1.2.3.4, a captive DNS answering every name with 1.2.3.4.
  - **Allowlist** (`net.allow`, `lib/IpAllowlist`): RFC 1918 ranges by default; the setup subnet 1.2.3.0/24 is always allowed. UART `net allow reset` is the last resort.
  - **Never log passwords.** Echoed command lines go through `console::redacted()`; a command with a secret argument gives a `redact` function.
  - **Testing the setup network from this PC:** use the second adapter "WiFi 2" with a fixed address (1.2.3.200/24, no gateway, no DNS), never DHCP. The setup network's DNS answers every name with 1.2.3.4 and would take over the PC's name lookups.
- **Console:** UART0, 115200, through the ESP-IDF UART driver (`main/uart_console.cpp`; `CONSOLE` in `app.h`). `printf`/`ESP_LOG` share the same driver. The main loop (console, button, changer, LED) runs in task `main` on core 1.
  - **Commands** are registered with `console::add` (`main/console.h`) by the module that owns them, in its `begin()`, and print to the `console::Out &` they're given, not to `CONSOLE`. `help` is generated.
  - **Settings** are declared once in the registry (`settings::registry()`, `main/settings_nvs.h`; `lib/Settings`) in the owning module's `begin()`, and saved in NVS (namespace `ard`). Keys are `group.name`, at most 15 characters. A module reacts through `onChange(key, cb, true)`; code on the USB path reads cached atomics, never the registry.
  - **Log ring:** everything printed to `CONSOLE`, every `[evt]` line and every ESP-IDF log line also goes to a 64 KB ring in PSRAM (`main/logtee.*`, `lib/LogRing`); console `log [n]` shows it. Listeners (`logtee::onLine`) run with the ring locked and may only copy.
- **Pins:** the whole allocation is in `main/pins.h` (DESIGN §10); take pins from there, never as literals. BOOT 0, LED 48, I2S amp LRC 42/BCLK 41/DOUT 40/SD 39, RC522 on SPI3 SS 4/SCK 5/MOSI 6/MISO 7/IRQ 15/RST 16, SD card on SPI2 IO_MUX pins CS 10/MOSI 11/SCK 12/MISO 13 (interim: SPI at 40 MHz, forced; moving to 4-bit SDMMC when the 4-bit breakout arrives, plan 08 §D), USB 19/20, UART0 43/44. `pins::idle()` holds the amp off, the RC522 in reset and both chip selects high until their drivers exist.
- **Status LED:** WS2812 on **GPIO48**, driven by `led_strip` (RMT). Blue 1% = disk in, green 2% = reading, red 2% = writing, red 1% = writes not yet saved to flash, off = no disk. No hold time: it mirrors activity every loop pass (~2 ms).
- **Storage:**
  - Images are in onboard flash (LittleFS, 9.9 MB, partition `spiffs`). The flash also holds two 3 MB app slots (`app0`, `app1`) for firmware updates with rollback (`partitions.csv`).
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
  CMakeLists.txt, sdkconfig.defaults, partitions.csv, dependencies.lock   (+ spiffs-flash target)
  main/main.cpp (wiring, app_main, UART line reader), main/app.h + main/uart_console.cpp (platform helpers, console::Out, CONSOLE),
    main/console.* (command registry; help/get/set/reset/log), main/drive_cmds.* (drive and storage commands),
    main/settings_nvs.* (settings registry in NVS), main/logtee.* (log ring),
    main/gw_device.* (protocol task, owns USB), main/usb_dwc2.* (USB controller),
    main/media.* (disk sets, images, PSRAM write-back cache),
    main/pins.* (GPIO allocation), main/button.*, main/drive_log.*, main/sound.* (settings, hook), main/status_led.* (WS2812 on GPIO48),
    main/net.* (Wi-Fi state machine, setup network, mDNS, SNTP; `wifi`/`net`/`ip`), main/net_dns.* (captive DNS task),
    main/hwtest.* (temporary `hw` bring-up tests: SD, RFID, amp)
  lib/AmigaMfm/  lib/DiskSet/  lib/GwProtocol/  lib/GwUsb/  lib/EventLog/  lib/BuiltinMedia/  lib/Settings/  lib/LogRing/
  lib/IpAllowlist/  lib/WebUtil/ (DnsReply.h: captive DNS packet builder)
  include/builtin_media.h                                generated: built-in disks + default disk sets
  data/disks.txt, data/images/                           the LittleFS image (spiffs-flash)
  diskimages/*.adf                                       optional, linked in as embedded:<name> (not in git)
  testdisks/                                             reference TEST_A-D ADFs (generated)
  tools/make_test_media.py, tools/latency_probe.py      test media; USB reply-latency probe (TEST_PLAN L1/L2; --dump DIR saves corrupt streams)
  platformio.ini, test/test_*/                           host unit tests only
hardware/case/, hardware/floppy/                         printable models (STL, Git LFS)
docs/DESIGN.md  docs/greaseweazle-protocol.md  docs/TEST_PLAN.md
reference/                                               read-only clones (git-ignored)
```