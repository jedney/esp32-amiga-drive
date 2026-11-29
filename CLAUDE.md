# CLAUDE.md – Retro Amiga Drive

## What this project is
A 3D-printed Commodore A1011-style external floppy drive built around an **ESP32-S3 N16R8**. The drive presents sets of Amiga disk images to **WinUAE** (Windows) and **Amiberry** (Linux/macOS) by emulating **one Greaseweazle floppy controller** over USB CDC, driven by the emulators' built-in **FloppyBridge** plugin. The BOOT button (GPIO0) cycles through a disk set (press: next disk; hold 1.5 s: remove; hold 10 s: setup network on; held during reset: ROM bootloader); touching the logo on the front does the same as a press, and a red drive light shows reads and writes (DESIGN §18). An RFID tag in each printed disk selects its collection (DESIGN §16); drive sounds come later.

## Git
- Repository: https://github.com/jedney/esp32-amiga-drive (**private** since 27 Nov 2026), branch `main`. One repository for the firmware, the 3D models (`hardware/`) and, later, the admin tool.
- Commit and push only when asked. Tag firmware releases `firmware-vX.Y`; tag other parts with their own prefix (e.g. `case-v1`).
- **Never commit commercial disk images** (e.g. the Deluxe Paint ADFs): `.gitignore` excludes `firmware/data/images/*` except `test_a/test_b.adf`, and all of `firmware/diskimages/`.
- Large binaries (STL, 3MF, STEP, ADF, …) go through Git LFS (`.gitattributes`), and so does the catalogue's source data `firmware/catalogue/amiga_min.json` (`fold-vectors.json` beside it is plain text).
- **Never commit `firmware/sdcard/`**: the git-ignored mirror of what goes onto a fresh SD card (the Deluxe Paint ADFs).

## Sources of truth
- `docs/DESIGN.md`: the firmware as built.
- `docs/greaseweazle-protocol.md`: what FloppyBridge and the `gw` tools send, and the emulation decisions (§6).
- `docs/usb-packet-loss.md`: resolved Issue #1, current diagnosis, default workaround, saved compatibility option and evidence limits. Historical hypotheses in the protocol/test history are not current blockers.
- `docs/TEST_PLAN.md`: the checks to run on each build.
- `docs/web-api.md`: the web API contract (guards, errors, endpoints, WebSocket messages, state providers). The `tools/webdev.py --mock` fixtures follow it; every new endpoint goes in it.
- `docs/WEB_UI.md`: the web UI: how a feature adds a setting, command, live data or page; theme tokens; components; the tip rules.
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
- **Web UI** (`firmware/web/`; read `docs/WEB_UI.md` first): no frameworks, no build toolchain, no CDN or anything from the internet (it must work offline on the setup network). **Every control has a plain-language tip** (`tip=` / `data-tip=`): `tools/check_web.py` fails the build without one, `webui::addPage` asserts one, and the settings registry refuses a setting or group without a label and tip (the drive stops at boot). Plain-language errors; works at 360 px with no horizontal scroll; theme tokens only, no colours of your own; `esc()` every value put into markup.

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
- **Unit tests:** `pio test -e native`. If `pio` isn't on PATH, use `~/.platformio/penv/Scripts/pio.exe`. `test_amigadb` needs `build/amigadb.bin` (`idf.py build` makes it, or `python tools/build_amigadb.py`): it fails without it, on purpose. `node tools/check_web_logic.mjs` checks the web page's copies of the drive's rules (`web/core/fold.js`, `diskname.js`, `crc32.js`) against `catalogue/fold-vectors.json` and `test/test_library/disk_names.json` (also read by `test_library`): change both sides together.
- **Catalogue** (DESIGN §15): `idf.py build` converts `catalogue/amiga_min.json` into `build/amigadb.bin` (`tools/build_amigadb.py`, stdlib only; it checks the known counts and fails, writing nothing, on any difference); `idf.py -p COMx amigadb-flash` writes it to partition `amigadb` (about 3.5 minutes; not part of `idf.py flash`; the data never changes). Converter checks: `py -V:3.13 -m unittest tools/test_build_amigadb.py`; `--verify build/amigadb.bin`. Console `catalogue [search|lookup|entry|verify|selftest|bench]`.
- **LittleFS image:** `idf.py -p COMx spiffs-flash` builds `data/` into a LittleFS image and flashes it (about 3.5 minutes).
  - It is **not** part of `idf.py flash`, because it replaces everything stored on the drive. **That erases the library** (`/db`): the next boot imports `data/disks.txt` into a fresh one.
  - It runs `littlefs-python` in `build/littlefs_venv`, made from **Python 3.13** (`py install 3.13`). littlefs-python has no wheel for Python 3.15, which is the IDF's Python here. See the top-level `CMakeLists.txt`.
  - Without a flashed image, the firmware formats the partition on first boot and imports its built-in disk list into the library. It also creates writable `/images/filea/test_a.adf` and `/images/savetest/test_b.adf` from the built-in disks (console `seed force` restores them, wherever the library has moved them).
- **Collections (disk sets)** come from the **library** (`/db/library.jsonl`, DESIGN §3): a fresh drive imports `/disks.txt` (or the built-in list) once, then renames it `disks.txt.imported`; editing `data/disks.txt` changes nothing on a drive that has a library (`POST /api/library/import`, or `spiffs-flash` for a fresh one). The first collection whose disks are all there is inserted at power-up (`drive.startup`). It is `dpaint`, on the **SD card** (`sd:/amiga/images/dpaint/dp5.2_1..4.adf`; local copies in the git-ignored `sdcard/amiga/images/dpaint/`, the TOSEC dumps the catalogue recognises): inserted at power-up when the card is in, skipped (with a log line) when it isn't. Internal storage keeps only the test images (`data/images/filea/test_a.adf`, `data/images/savetest/test_b.adf`).
  - **Files live in `images/<collection folder>/<file>`** on both volumes (a disk in no collection: `images/`; DESIGN §3 "Where files live"). The storage task moves files there itself (never the collection in the drive), copies a file disk put into a second collection (a disk's file belongs to one collection; built-in disks are exempt), and imports files copied in on a PC at power-up, on every card mount and on Rescan: a folder becomes a collection; a missing disk's file found elsewhere is relinked.
  - The Library page adds disks from the browser (`POST /api/disks/upload`, `main/api_upload.cpp`; DESIGN §3 "Adding disks"): drag-and-drop, folders, `.adz`/`.zip` unpacked in the browser, blank formatted disks, a rescan of the storage for files copied on a PC (`POST /api/storage/rescan` + `POST /api/disks/import`). `PUT /api/storage/{vol}/file` writes a raw file (≤ 2 MB, never over one, never in `/db`).
  - `newdisk` + `gw write` copies an image in over USB without reflashing; `newdisk` adds it to the library without a collection (`POST /api/disks/<id>/insert` puts it in on its own).
  - Console: `disks`, `coll`, `disk`, `trash`, `library stats|compact|export|rescan`, `reload`.
  - ADFs in `diskimages/` are linked into the firmware as `embedded:<name>` (naming rule in `main/CMakeLists.txt`).
- **Regenerate test media:** `python tools/make_test_media.py --header include/builtin_media.h --data data` (writes `testdisks/`, `include/builtin_media.h`, `data/disks.txt`).
- **Hardware checks:** you can't see the board, so ask the user for anything visual (the LED) or emulator-based. `gw` finds the drive without `--device` (Greaseweazle VID/PID); the emulator must be closed, as it holds the port.
  - `gw info`
  - `gw read --format amiga.amigados out.adf`
- **RFID checks:** console `rfid` (reader and tag), `rfid tags`, `rfid sim <uid>|off` (a simulated tag: everything but the radio, also without a reader). You can't present real tags: ask the user (TEST_PLAN R2–R4).
- **SD card checks:** console `sd` (state), `sd test [MB]` (read/write check in the background; result in the log), `sd simulate remove|back|other|off` (hot removal without touching the card: DESIGN §14). W25–W29 need a mounted card. You can't pull or swap the card: ask the user for the physical checks.
- **Web checks:** `tools/webtest.py --host amigadrive.local` (W1–W51 and W56–W59; W59, the drive light, needs `--gw`; Python 3.13 venv with `tools/requirements-dev.txt`; W41 needs `--gw "<command that runs gw>"`). W35 uploads to the drive's memory: it holds only about four 880 KB images, so the other upload checks use the SD card. W8 changes the allowlist through the UART console (`--uart COM15`) and always restores it. W43–W46 use simulated RFID tags (`POST /api/rfid/sim`). W47–W49 start the pretend OpenAI server (`--fake-port`, 8089; the PC's firewall must let the drive reach it) and refuse to run while the drive holds a real key. `--loop <s>` repeats W1–W7 as web load for the USB tests.
- **Web UI without flashing:** `tools/webdev.py --drive <ip>` (open `http://localhost:8080/?ws=<ip>`; the WebSocket needs `set web.devOrigin http://localhost:8080` on the drive, reset it afterwards) or `--mock` (`?mock=1`, fixtures in `tools/webdev_fixtures/`, which must never hold real network names, addresses or MACs: the repository may be shared).
- **USB latency probe:** `tools/latency_probe.py --mode mixed --seconds 60` (Python 3.13 venv with `pyserial`; finds the drive by VID:PID). Worst reply must stay under 250 ms (FloppyBridge gives up at 2.2 s), with no timeout and no corrupt stream. Run it after any change that adds work on the device. Never let a test host change serial settings mid-run: on Windows each pyserial `timeout` change sends SET_LINE_CODING to the drive.

## Constraints
- **Platform:**
  - **Plain ESP-IDF 6.1** (Arduino-ESP32 was removed in firmware 0.19). Registry components, pinned in `main/idf_component.yml`: `joltwallet/littlefs`, `espressif/led_strip`, `espressif/mdns` and `bblanchon/arduinojson` (ArduinoJson 7, used by `lib/Settings`, `lib/Library` and the web API; documents through `lib/JsonAlloc`; the native tests get it through `platformio.ini` `lib_deps`). Add a component only when it earns its place: each one is code, build time and attack surface (Arduino's dependencies were what blocked IPv6-off).
  - Don't change the board settings (`sdkconfig.defaults`, `partitions.csv`) unless needed.
- **USB:**
  - The native port runs our port of **Greaseweazle's own USB stack**: `lib/GwUsb` (device core, descriptors, CDC-ACM requests, byte-stream link; host-tested) and `main/usb_dwc2.*` (the ESP32-S3's DWC2 controller). Descriptors as a real Greaseweazle: one non-composite CDC-ACM function, endpoints 0x81, 0x02, 0x83, 64 bytes, Full Speed.
  - **Only the protocol task (`gw`, core 0) touches USB.** It polls the controller; the interrupt only wakes it (and masks itself). Never call `lib/GwUsb` or `main/usb_dwc2.*` from another task: that is the kind of cross-core race this design exists to avoid.
  - **The DWC2 FIFO RAM is 200 words** (`GHWCFG3`), not 256: the top 56 lines are reserved for endpoint information. Size FIFOs from `GHWCFG3`; going past the end wedges the IN endpoint (protocol doc §6.1).
  - **FIFO access is atomic:** a packet goes into a TX FIFO, or out of the RX FIFO, inside a critical section, and nothing else may touch the controller meanwhile (the interrupt handler masks itself at the CPU, never in a USB register). Breaking this corrupted streams now and then.
  - **The FIFO code runs from IRAM** (`read_packet`, `start_in`: `IRAM_ATTR`, no library calls inside, enable and fill in one critical section).
  - **Diagnosed packet loss (GitHub #1):** Windows receive-buffer flow control stops a continuous USB reader and can discard a partly received bulk IN URB before it reaches the serial reader. The first elevated ETW capture accounts for an exact 64-byte hole. A later symbolised stack identifies `usbser.sys!UsbSerStopUSBReadWorker → WdfIoTargetStop → IoCancelIrp` initiating a cancellation containing the exact missing 192 bytes: 524,098 successful + 192 cancelled = all 524,290 expected bytes including ACK. Static analysis of the matching installed usbser binary shows a 75% buffer high-water stop and 50% restart; WDF's continuous reader forces cancellation and skips the data callback on cancelled completions (protocol §6.1). This identifies the captured host-side failure, not every historic corruption or every Windows version. In diagnostic full-64 mode, `usb_dwc2.cpp` inserts a timing gap after each 4096 full-packet bytes; gaps reset on short packets, bus reset and cancelled output, including cancellation between packets; recovery reloads must not advance them. The original two-tick delay passed normal soaks but failed the newer deliberate-reader-pause check: short clean runs are insufficient. Any timing change must pass L2 **with Wi-Fi connected and scanning** (`wifi scantest <s>`; TEST_PLAN L2-W), independent L3, and L3 with `-SourcePauseMs 100`. Keep dumps and analyse the holes. `tools/usb_trace.ps1` + `tools/usb_trace_analyse.py` provide host-side byte accounting; the trace requires elevation. Call stacks additionally require WPR stack capture and image rundown; investigation profiles and exact-hole reports are under `temp/`.
  - **Packet-pattern decision (0.49):** the descriptor MPS is still 64, but the default payload limit is **63**, ending each host USB read with one short packet while preserving the CDC byte stream. This explicit fidelity deviation avoids the partial-read cancellation window; L3, L3-S and loaded L2 pass with over 1.1 GB checked (protocol §6, TEST_PLAN). FloppyBridge consumes serial byte counts, not USB packet boundaries. ReadFlux/SourceBytes ACKs remain standalone short packets. A pending flush must backpressure later writes, even with a busy endpoint. An exact multiple of 63 ends without an extra ZLP; in full-64 mode an exact multiple of 64 still needs one. Multi-packet transfers remain off. **From 0.52, retain `usb packet <63|64>` as a saved compatibility choice** (`usb.packet`, enum, default 63, NVS). `set`/`get` work too; `reset usb.packet` removes the override and returns to 63. The USB task applies the loaded value before connecting, and applies runtime changes through its atomic queue. Keep 64 available for other hosts even though it can reproduce the Windows loss. Batch and pacing remain temporary diagnostics. Change settings with the host idle; restore `usb packet 63` after experiments. Packetisation changes must pass L2 and both ordinary/delayed-reader L3 checks; configuration-only changes additionally need boot/persistence checks.
  - **Full-64 alternative rejected (0.50; restored in 0.51):** even a ZLP after every full 64-byte data packet loses data: 64 bytes at offset 12,352, with the same `UsbSerStopUSBReadWorker` cancellation stack and exact USB byte accounting. Data and terminator are separate bus transactions. The experiment was removed; 0.51 restores 0.49's transport logic. Do not treat mid-stream ZLPs or timing gaps as an established fix. **The owner requires a firmware-only remedy (27 Nov 2026); no Windows registry/driver changes.** Static analysis finds `RxBufferSize`, but it can only increase the buffer and its quarter-sized USB reads, not select single-packet reads. Protocol §6.1 records the evidence and limitations.
  - **Host-stall timeout (3 s):** output the host never takes is dropped, and a WriteFlux/SinkBytes whose data stops is abandoned, so the next session starts clean without clear comms (FloppyBridge never sends one). A USB bus reset also stops the motors and deselects, as Greaseweazle.
  - DTR is tracked (no effect on the protocol): `gwdev::emulatorConnected()` = DTR raised and a command within 5 s. Console `status` shows it; the web UI's USB chip shows a plug (computer connected), a computer (emulator), or nothing; `usbMounted()` = configured and the bus not suspended (no VBUS sense: an unplugged cable shows only as suspend); `gwdev::logHostChanges()` (main loop, flags only) logs each change held for 1 s.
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
  - **Setup network** (until the drive joins your Wi-Fi, after a failed join, or BOOT held 10 s): SSID `RetroAmigaDrive`, password `retroamigadrive`, the drive at **1.2.3.4/24**, DHCP leases .10–.60, DNS and DHCP option 114 pointing at 1.2.3.4, a captive DNS answering every name with 1.2.3.4.
  - **Allowlist** (`net.allow`, `lib/IpAllowlist`): RFC 1918 ranges by default; the setup subnet 1.2.3.0/24 is always allowed. UART `net allow reset` is the last resort.
  - **Never log passwords.** Echoed command lines go through `console::redacted()`; a command with a secret argument gives a `redact` function.
  - **Testing the setup network from this PC:** use the second adapter "WiFi 2" with a fixed address (1.2.3.200/24, no gateway, no DNS), never DHCP. The setup network's DNS answers every name with 1.2.3.4 and would take over the PC's name lookups.
- **Web** (`main/web.*`, `main/web_ws.*`, `main/webui.*`, `main/api_*.cpp`; DESIGN §12, `docs/web-api.md`):
  - Guards, in order: the allowlist when the connection opens (closed before any request is read); the `Host` header (302 to http://1.2.3.4/ on the setup network, else 421); `X-ARD: 1` and a same-site `Origin` for POST/PUT/PATCH/DELETE; JSON bodies `application/json` ≤ 16 KB; Host and Origin for the WebSocket. CORS preflights are refused except for `web.devOrigin`.
  - Add routes with `web::on(method, pattern, fn, flags)` in a module's `begin()`, live data with `state::provide()`, menu pages with `webui::addPage()`. Every error is `{"error","message"}` with plain language.
  - **Never do file I/O or anything slow in the server task.** Flag such a route `web::ASYNC` (it runs in one of three web workers; all busy → 503). Only the server task sends WebSocket frames (the hub queues them).
  - `malloc` above 4 KB goes to PSRAM (`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096`): at IDF's 16 KB default a settings response took internal free RAM down to 16 KB. Ask for internal/DMA memory with `heap_caps_malloc` where it's needed. Watch `sys.heapMin` (`GET /api/state`).
  - **Declare every JSON document as `JsonDoc` (`lib/JsonAlloc`), never `JsonDocument`:** its allocator puts the document in PSRAM (set at the start of `main.cpp`'s setup). ArduinoJson's blocks are all under 4 KB, so a plain `JsonDocument` stays in internal RAM (a settings response took ~33 KB of it before 0.82). Functions may take a `JsonDocument &`. The settings registry's map nodes and option arrays use the same allocator (`settings::NodeAlloc`; ~17 KB moved out of internal RAM in 0.101), and its labels and tips are pointers to literals (~12 KB more with the arrays, 0.108).
  - **Internal RAM is the scarce resource** (~53 KB free after boot on 0.108). Anything between ~1 and 4 KB that lives long or is copied around (long strings, map nodes, task stacks) lands there: reserve big buffers above 4 KB, give long-lived tasks PSRAM stacks if they never write flash (`xTaskCreatePinnedToCoreWithCaps`), and check `sys.heapMin` per check after a change.
  - `firmware/web/` is packed into the firmware at build time (`tools/pack_web.py`: gzip, ETags; it runs `tools/check_web.py` first). It needs no build toolchain: plain ES modules and CSS. Icons: 16 × 16 pixel art in `tools/icons.txt` → `python tools/make_icons.py` → `web/img/`.
- **Console:** UART0, 115200, through the ESP-IDF UART driver (`main/uart_console.cpp`; `CONSOLE` in `app.h`). `printf`/`ESP_LOG` share the same driver. The main loop (console, button, changer, LED) runs in task `main` on core 1.
  - **Commands** are registered with `console::add` (`main/console.h`) by the module that owns them, in its `begin()`, and print to the `console::Out &` they're given, not to `CONSOLE`. `help` is generated.
  - **Settings** are declared once in the registry (`settings::registry()`, `main/settings_nvs.h`; `lib/Settings`) in the owning module's `begin()`, and saved in NVS (namespace `ard`). Keys are `group.name`, at most 15 characters. A module reacts through `onChange(key, cb, true)`; code on the USB path reads cached atomics, never the registry. **Labels, titles and tips (settings, options, groups) must be string literals:** the registry keeps the pointer and never copies the text, so never give it a `c_str()` of a temporary.
  - **Log ring:** everything printed to `CONSOLE`, every `[evt]` line and every ESP-IDF log line also goes to a 64 KB ring in PSRAM (`main/logtee.*`, `lib/LogRing`); console `log [n]` shows it. Listeners (`logtee::onLine`) run with the ring locked and may only copy.
- **Pins:** the whole allocation is in `main/pins.h` (DESIGN §10); take pins from there, never as literals. BOOT 0, LED 48, I2S amp LRC 42/BCLK 41/DOUT 40/SD 39, **touch logo GPIO1** (touch channel 1), **drive light GPIO21** (LEDC, no resistor, `GPIO_DRIVE_CAP_2`, never higher; neither is wired to the bench board yet, 29 Nov 2026), RC522 (3.3 V, confirmed 29 Nov 2026) on SPI3 SS 4/SCK 5/MOSI 6/MISO 7/IRQ 15 (unused: polled)/RST 16 (driver `main/rfid.*`, which owns RST and SS: `pins::claimRfid()`), SD card (a 3.3 V SPI module, no card-detect pin; the user's answers, 27–28 Nov 2026) on SPI2 IO_MUX pins CS 10/MOSI 11/SCK 12/MISO 13 (SPI at 40 MHz, forced past the 20 MHz the card agrees to: `sd.mhz`; the user keeps this SPI module, no 4-bit SD mode for now), USB 19/20, UART0 43/44. `pins::idle()` holds the amp off, the RC522 in reset, both chip selects high and the drive light off until their drivers exist (the SD card's CS belongs to `main/sdcard.*` once it starts: `pins::claimSd()`; the RC522's RST and SS to `main/rfid.*`; the light to `main/activity_led.*`: `pins::claimActivityLed()`). It must not use `gpio_config` on the light's pin: that reserves it and LEDC warns.
- **Status LED:** WS2812 on **GPIO48**, driven by `led_strip` (RMT). Blue 1% = disk in, green 2% = reading, red 2% = writing, red 1% = writes not yet saved to flash, off = no disk. No hold time: it mirrors activity every loop pass (~2 ms).
- **Drive light:** the front panel's red LED on **GPIO21** (`main/activity_led.*`, LEDC). On while the host reads or writes; **off while only the cache is saved**, when idle and with no disk. Brightness `leds.front`. It never changes the status LED's behaviour.
- **Touch logo** (`lib/TouchKey`, `main/touch_logo.*`, `main/api_touch.cpp`; DESIGN §18): the ESP-IDF `touch_sens` driver (never the legacy `touch_pad`), read by the main loop on core 1 every 20 ms; **it never touches USB or the media lock**. A tap is a short BOOT press. **Inactive until calibrated** (`touch.thresh` 0), during a calibration, and for `touch.lockMs` after a tag arrives or leaves (`rfid::service()` calls `touchlogo::lockout`). Test without a finger: `touch sim <delta> [ms]`.
- **Storage:**
  - Images are in onboard flash (LittleFS, 5.3 MB, partition `spiffs` 0x550000 at 0x610000) or on the SD card. The flash also holds two 3 MB app slots (`app0`, `app1`) for firmware updates with rollback, and the read-only catalogue `amigadb` (data subtype 0x40, 0x490000 at 0xB60000: the file rounded up to 64 KB, no spare room) (`partitions.csv`). Changing the table erases LittleFS; a bigger catalogue needs a new table, flashed over USB.
  - **Never do file I/O while a USB command waits for it, or while holding the media lock.** LittleFS rewrites the rest of a file on a mid-file write (5–8 s for an 880 KB image), and FloppyBridge gives up after 2.2 s. Inserted images live in PSRAM; the `storage` task in `main/media.cpp` loads and saves them (protocol doc §6, "Write persistence").
  - **Code runs from PSRAM** (`CONFIG_SPIRAM_XIP_FROM_PSRAM`, ~1.45 MB), so flash writes don't turn the cache off and don't stall the USB task (DESIGN §6; flash auto-suspend isn't supported on this BOYA flash). **Don't keep flash mapped:** a mapping without `SPI_FLASH_MMAP_FLAG_BLOCKS_WRITE` brings the stall back for every write, and one with it holds all writes off until unmapped. Map briefly with the flag, or use `esp_partition_read`. The catalogue (`main/catalogue.*`) maps its partition per call with `ESP_PARTITION_MMAP_BLOCKS_WRITE` and copies results out: **inside a mapping never write flash, take another lock or wait** (a writer blocked on the mapping could hold what you wait for); callers only get copies.
  - LittleFS buffers come from PSRAM (`CONFIG_LITTLEFS_MALLOC_STRATEGY_SPIRAM_PREFER`).
  - **The library** (`lib/Library`, `main/library_store.*`, DESIGN §3) is always in internal storage: an append-only JSON Lines journal (`/db/library.jsonl`) replayed into PSRAM at boot, compacted by write-new-then-rename in the storage task's spare time. Writes append while holding the library mutex, never the media lock; lock order is library, then media (media never calls the library). Web routes that change it are `ASYNC`. After each change `media::setSets()` gets the collections (no I/O). Don't hold an image file open in the background (the checks take `fileMtx`): esp_littlefs refuses to rename or delete an open file.
  - Disks in the Trashcan have their files in `/trash/<id>-<file>` (on the SD card: `sd:<sd.root>/trash/`).
  - **New images** (uploads, blank disks) wait in PSRAM, one at a time, and are written in one pass (`.part`, `fsync`, rename: `libstore::addImage`). An 880 KB write takes ~0.9 s on the SD card but **~10.6 s in internal flash** (4 KB erases); L1 stays inside the limit either way (TEST_PLAN L1-Up).
  - **Two volumes:** internal (`/…`, LittleFS at `/littlefs`) and the **SD card** (`sd:/…`, FAT32 at `/sd`; `main/sdcard.*`, DESIGN §14). **Settings and the library always stay internal;** images (and, later, label art) go where `storage.images`/`storage.labels` say. Resolve every path with `storage::resolve()` / `media::fullPath()` (`lib/StoragePaths`), never by gluing mount points.
  - **Every file operation on `/sd` holds an `sdcard::Busy`** for its whole length (open to close) and gives up with "The SD card isn't in." when it's false. The `sd` task alone mounts and unmounts; it polls the card (CMD13) only while no `Busy` is held, and waits for them before unmounting. Never touch `/sd` without one.
  - The storage task keeps the inserted SD image's file open between saves (closed on eject, `media::flushNow`, card removal). Changes to an image whose card was taken out are kept as orphans in PSRAM until the same card comes back (lost at power-off).
  - SD transfers into PSRAM bounce through a temporary 8 KB internal DMA buffer the SD driver allocates per transfer; the bus and driver hold ~7 KB of internal RAM. Watch `sys.heapMin`.
- **RFID** (`lib/Rc522`, `lib/RfidTracker`, `main/rfid.*`, `main/api_rfid.cpp`; DESIGN §16):
  - **Only a tag's UID is read; nothing is ever written to a tag.** Any ISO 14443-A tag works (NTAG stickers 7 bytes, MIFARE Classic 4 bytes); the user hasn't chosen the printed floppies' tags yet.
  - The `rfid` task (core 1, priority 2) polls every 150 ms and never touches USB or the media lock; the main loop (`rfid::service()`) acts on arrivals and departures. A tag leaving ejects only the collection that tag put in. A reader that stops answering isn't a tag leaving: the disk stays in.
  - `lastSeen` is written at most once an hour per tag (journal wear).
- **Labels** (`lib/LabelPrompt`, `main/label_store.*`, `main/label_gen.*`, `main/api_labels.cpp`; DESIGN §17):
  - **One label per collection** (the user's decision, 29 Nov 2026), never per disk: `Collection.label` is the picture's path, changed only by `libstore::setLabel` (collection edits keep it). `Disk.label` and `Collection.cover` are unused, kept for older journals.
  - **JPEG** (a PNG/WebP copied in on a PC stays as it is), in `labels/<folder>/<folder>-label.jpg` beside `-thumb.jpg` (made by the page: the drive never re-encodes), on the volume `storage.labels` chose; the folder follows the collection like its images folder. Every change to a label's files holds the labels lock; lock order labels, then the library; the storage task only tries it.
  - **The brief is the user's text verbatim** (`main/label_prompt_default.txt`, from `plan/reference/label-prompt-template.md`; `labels.brief`'s default). Don't edit it.
  - **The OpenAI key (`labels.key`) is write-only and never logged; neither is the prompt** (log its length and the collection id). It goes only to `labels.endpoint`. Reference artwork goes to OpenAI as image URLs it fetches itself: the drive never downloads it. No Claude API (the user's decision).
  - The label job's task has its stack in PSRAM (internal RAM is short), so it never writes flash itself: a web worker saves the candidate. Strings near 4 KB (the 3.5 KB brief) land in internal RAM: keep them in buffers above `settings::BIG_TEXT`.
  - **Testing:** `tools/fake_openai.py` (W47–W49 start it in `webtest.py`); the drive must hold no real key then. A real generation needs the user's key, entered by the user in the web UI, never in chat or files (TEST_PLAN LBL-R).
- **Licences:**
  - Greaseweazle (`usb.py`, firmware): Unlicense. Fine to follow closely.
  - Adafruit_Floppy: MIT. Keep its notice if you copy code.
  - Arduino MFRC522 library (github.com/miguelbalboa/rfid): Unlicense (checked 29 Nov 2026). `lib/Rc522` is written from the datasheet and ISO 14443-3, with that library read for behaviour; fine to follow closely.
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
    main/media.* (collections in the drive, images, PSRAM write-back cache, quick insert),
    main/library_store.* (the library: journal, compaction, Trashcan files, background disk checks, drive.startup; coll/disk/trash/library),
    main/pins.* (GPIO allocation), main/button.*, main/drive_log.*, main/sound.* (settings, hook), main/status_led.* (WS2812 on GPIO48),
    main/net.* (Wi-Fi state machine, setup network, mDNS, SNTP; `wifi`/`net`/`ip`), main/net_dns.* (captive DNS task),
    main/web.* (HTTP server, guards, routing, workers, static files; `web`), main/web_ws.* (WebSocket hub, state providers),
    main/webui.* (menu manifest), main/api.h + main/api_system/drive/settings/console/net/library.cpp (JSON API handlers; api_drive: DF0 endpoints, drive + tracks providers, disk toasts; api_library: disks, collections, Trashcan, import/export, the library provider, the Trashcan page; api_storage: volumes, files, SD card, moves, jobs, orphans, the sd/storage providers, the Storage page),
    main/sdcard.* (the SD card: SPI2 bus, mount, presence polling, Busy, format, sd test; `sd`), main/storage.* (path resolution, where new files go, move jobs; `storage`),
    main/catalogue.* (the software catalogue: mapped per use, boot CRC check; `catalogue`), main/api_catalogue.cpp (its API),
    main/api_upload.cpp (uploads, blank disks, downloads, the storage rescan and import, PUT storage files; the Library/Collections pages are registered in api_library),
    main/rfid.* (the RC522 on SPI3: polling task, what tags do, simulation; `rfid`), main/api_rfid.cpp (the RFID API, the rfid provider, the RFID Tags page),
    main/label_store.* (label pictures as files: save, candidate, accept, placement, PC import, moves), main/label_gen.* (label settings, the prompt, the OpenAI job; `labels`),
    main/touch_logo.* (the touch logo: sensor, actions, calibration, test mode, simulation; `touch`),
    main/activity_led.* (the red drive light on GPIO21; `led`), main/api_touch.cpp (the front panel's API; providers touch, leds),
    main/api_labels.cpp (the labels API, the Labels page), main/label_prompt_default.txt (the user's label brief, verbatim, embedded),
    main/hwtest.* (temporary `hw beep` bring-up test: the amp)
  lib/AmigaMfm/  lib/DiskSet/  lib/GwProtocol/  lib/GwUsb/  lib/EventLog/  lib/BuiltinMedia/  lib/Settings/  lib/LogRing/
  lib/Library/ (disks, collections, tags; journal replay/compaction, search, disks.txt import/export; DiskName: what a file name says)  lib/AdfFormat/ (CRC32, SHA-1, blank formatted disks)  lib/JsonAlloc/ (JsonDoc: JSON documents with a settable allocator)
  lib/IpAllowlist/  lib/WebUtil/ (DnsReply.h: captive DNS packet builder; WebUtil.h: URL/query/route parsing, Host/Origin guard, ETags, UTF-8)
  lib/StoragePaths/ (internal and sd: paths, user path checks, safe image file names, track rounding, the card removal debouncer)
  lib/AmigaDb/ (the catalogue reader over a (pointer, length) view: CRC lookup, tiered title search, IDs, images, URLs; -O2)
  lib/Rc522/ (MFRC522 driver over SpiBus/ResetPin/Clock: WUPA, anticollision, SELECT, HLTA; UIDs only)  lib/RfidTracker/ (arrived/left from the polls)
  lib/LabelPrompt/ (the label prompt: brief + content template filled from a collection; reference artwork choice)
  lib/TouchKey/ (the touch logo: tap/hold/stuck with hysteresis and lockout; calibration maths and grades)
  web/                                                   the admin web UI (packed into the firmware by tools/pack_web.py): index.html, app.js (shell),
                                                         core/ (api, ws, store, router, registry, tips, ui, wizard, uploads, catalogue, zip, crc32, fold, diskname, labelart), components/ (ard-* elements), pages/ (page.js base, drive, library, collections, library-shared, rfid, labels, storage, console, settings + settings-panels, trash, about),
                                                         css/ (layers, reset, tokens, base, components, themes, print), fonts/ (Topaz Unicode, ISC), img/ (generated icons)
  include/builtin_media.h                                generated: built-in disks + default disk sets
  data/disks.txt, data/images/                           the LittleFS image (spiffs-flash): disks.txt + images/filea/test_a.adf, images/savetest/test_b.adf
  catalogue/                                             amiga_min.json (LFS), README.md, fold-vectors.json: the catalogue's source (amigadb-flash)
  sdcard/                                                not in git: what goes onto a fresh SD card (amiga/images/dpaint/dp5.2_*.adf)
  diskimages/*.adf                                       optional, linked in as embedded:<name> (not in git)
  testdisks/                                             reference TEST_A-D ADFs (generated)
  tools/make_test_media.py, tools/latency_probe.py      test media; USB reply-latency probe (TEST_PLAN L1/L2; --dump DIR saves corrupt streams)
  tools/usb_check.ps1                                    USB integrity check, independent of the probe (PowerShell 7; SourceBytes + ReadFlux; TEST_PLAN L3)
  tools/pack_web.py, tools/check_web.py, tools/webdev.py (+ webdev_fixtures/), tools/webtest.py, tools/requirements-dev.txt   web UI packer; tip check (and `node --check` of every script, where Node is installed); dev server (proxy/mock); board API checks W1–W51, W56–W59
  tools/fake_openai.py                                   a pretend OpenAI image API for the label checks (stdlib; draws its own JPEG)
  tools/check_web_logic.mjs                              the web page's fold, file-name parser and CRC32 against the shared vectors (Node)
  tools/make_icons.py, tools/icons.txt                  the web UI's pixel-art icons
  tools/build_amigadb.py, tools/test_build_amigadb.py    the catalogue converter (amiga_min.json -> build/amigadb.bin) and its checks
  platformio.ini, test/test_*/                           host unit tests only
hardware/drive/                                          A1011 reference model + photo; drive_module_v2/ (mechanism module: STL, source, case interface); touch_logo/ (logo electrode, coupon); README: index, what the case still needs, decisions
hardware/floppy/                                         the printed floppy disk parts (STL, Git LFS)
docs/DESIGN.md  docs/greaseweazle-protocol.md  docs/TEST_PLAN.md  docs/web-api.md  docs/WEB_UI.md
reference/                                               read-only clones (git-ignored)
```
