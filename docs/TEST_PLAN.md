# Retro Amiga Drive – Test plan

The checks to run on each firmware build. Commands and paths are relative to `firmware/`: run `idf.py`, `pio` and the tools from there.

**Latest: version 0.36 (26 Nov 2026):** Wi-Fi (setup network, join, fallback, mDNS, SNTP, allowlist, captive DNS). Unit tests 125/125. N2, N3, N5, N6 pass on the board. N1 (a device on the setup network), N4 (BOOT 10 s) and L1-W with a device on the setup network wait for the user. **Open:** while the drive scans for Wi-Fi networks, USB streams have lost whole packets on some runs (protocol doc §6.1). 0.36 ran 1,800 s of L2-W clean, but 0.35, differing only by a counter, did not.

**Before: version 0.28 (25 Nov 2026):** settings registry (NVS), console command registry and log ring: unit tests 106/106; settings persist across a reset, session settings don't; T2–T9 and L1 pass (L1 also with `opt trace all` and console load). 0.26: SD card timing (H4): 20 MHz SPI reads an 880 KB image in 584 ms; 40 MHz (forced) in 401 ms. 0.23: temporary `hw` bring-up tests; H1 (SD card), H2 (RFID) and H3 (amplifier) pass. 0.22: SD card moved to the SPI2 IO_MUX pins (CS 10, MOSI 11, SCK 12, MISO 13); boots, USB enumerates. 0.21: the pin allocation (`main/pins.h`) and idle levels, L1 passes. 0.20: T1–T9, T12, L1 and L2 pass (see §6). T10, T11 and T13 need the user (LED, WinUAE) and haven't been repeated since 0.1.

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
- the settings registry: defaults, validation messages, session settings, secret masking, the restart flag, the store round trip, JSON in and out, key length, callback order
- the log ring: wraparound, the gap signal, long lines, sequence numbers
- the IP allowlist: parsing, host-bit masking, defaults, the always-allowed setup network, range boundaries, lockout detection
- the captive DNS reply: A, AAAA, ANY, the RD bit, multi-question and EDNS queries, malformed and truncated packets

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
| S1 | Settings: `set drive.gapMs 2500`, reset the ESP, `get drive.gapMs`; then `opt gap 1500`, `get drive.gapMs` | 2500 after the reset; then 1500 |
| S2 | `set drive.gapMs 50`; `set drive.jitter on`, reset the ESP, `get drive` | A plain-language error ("Eject gap must be between 300 and 10000 ms."), nothing changed; jitter off after the reset (session setting) |
| S3 | `log 20` after T5 with `opt trace on`, and after `hw sd` | Recent lines with source `console`, `evt` (`WRITEFLUX c40 h0 changed sectors 0,3`) and `sys` (ESP-IDF `W (…)`/`I (…)` lines) |
| N1 | Setup network: `wifi forget`. From a phone, or from the PC's second adapter **WiFi 2 with a fixed address 1.2.3.200/24, no gateway, no DNS** (never DHCP: the setup network's DNS would take over the PC's name lookups): join `AmigaRetroDrive` / `amigaretrodrive`; `ping 1.2.3.4`; `nslookup example.com 1.2.3.4` | The phone gets an address in 1.2.3.10–60 (a "no internet" note is expected); ping answers; `nslookup` answers 1.2.3.4 for any name; `wifi` shows 1 device and a rising DNS-answer count |
| N2 | `wifi join <ssid> <password>` on the home network; then from the PC `ping -4 amigadrive.local` | `wifi: joined "<ssid>" as <ip> (amigadrive.local)` within 30 s; ping answers; the echo and `log` show the password as `********`; `time: set from pool.ntp.org` within a minute; the setup network turns off 60 s after the join. After a reset: joined again, the setup network never comes on. |
| N3 | `wifi join <ssid> wrongpassword` | Within ~30 s: `couldn't join "<ssid>": Wrong password. Retrying every 2 minutes.` and the setup network comes on |
| N4 | Hold BOOT 10 s | The disk is removed at 1.5 s; at 10 s `setup network forced on`. `wifi ap off` (or a restart) rejoins the saved network. |
| N5 | IPv4 only: `ip`; `ping -6 amigadrive.local` from the PC | `IPv4 only`, no IPv6 address; `ping -6` can't find the host |
| N6 | `net allow add 10.1.2.3/16`, `net allow add 10.1.0.0/16`, `net allow remove 10.1.0.0/16`, `net allow add 192.168.1.0/33`, `net allow reset`; `set wifi.pass x12345678` | Stored as `10.1.0.0/16` (host bits noted); duplicate refused; removed; `/33` refused with a plain-language error; defaults back; the `set` echo shows `********` |
| L1-W | L1 with Wi-Fi load: connected to the home network, `wifi scantest <s>` running for the whole probe (scans back to back, silent console), `ping -l 1400` from the PC, and a device on the setup network (`set ap.mode always`). L2-W: the same for 1,800 s. Use `latency_probe.py --dump DIR` to keep any corrupt stream. | As L1: worst reply below 250 ms, no timeout, **no corrupt stream** |
| H1 | SD card (temporary bring-up test): FAT32 card in, console `hw sd` | Card info printed (type, size); `/sd/hwtest.txt` with the firmware version is written, read back identically and deleted; `HWTEST sd PASS` |
| H4 | SD timing (temporary): `hw sdbench 20000`, then `hw sdbench 40000 force` | The four `dp5.2_*.adf` images are copied from flash to the card, read back, verified and deleted; per-file and average write/read times printed; `HWTEST sdbench PASS` |
| H2 | RFID (temporary): `hw rfid 90`; present card 1, wait for the chirp, then card 2 | `VersionReg` 0x91/0x92 (genuine) or a known clone; two different UIDs printed, a chirp for each; `HWTEST rfid PASS` |
| H3 | Amplifier (temporary): `hw beep` | **User:** a 3 s 880 Hz tone rises from silence to full volume over 1.5 s and falls back to silence, with no pops |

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
| 0.23 | 25 Nov 2026 | Temporary `hw` bring-up tests (`main/hwtest.cpp`). Unit tests 87/87. **H1 pass:** SL16G SDHC, 15,193 MB, 20 MHz SPI, FAT 15.91 GB free; write/read-back/delete OK. **H2 pass:** RC522 VersionReg 0x92 (MFRC522 v2.0); cards E9:92:B0:29 and 77:CF:85:8E (both 4-byte, SAK 0x08, MIFARE Classic 1K). **H3 pass** (user heard the rise and fall, no pops). USB still mounted after the tests. |
| 0.24–0.26 | 25 Nov 2026 | `hw sdbench` (H4). Data goes through a 32 KB DMA-capable buffer in internal RAM; write = open + write + fsync + close. **20 MHz** (7 runs): read 584 ms per 880 KB image (1.51 MB/s) every time; write 1,021 ms on average (808 ms steady, 1.09 MB/s; single files up to 2.4 s when the card does housekeeping). **40 MHz:** asking `SDMMC_FREQ_HIGHSPEED` still gives 20 MHz: the card (SCR spec 2, CCC SWITCH yes) does not enter high-speed mode in SPI mode. **Forced 40 MHz** (out of spec, 0.26, 2 runs): read 401 ms (2.19 MB/s, +46 %); write 1,057 ms on average (~610 ms steady, 1.43 MB/s; first file after mount up to 2.7 s). All files verified. Unit tests 87/87. |
| 0.27–0.28 | 25 Nov 2026 | Settings registry in NVS (`lib/Settings`, ArduinoJson 7), console command registry (`main/console.*`, generated `help`), log ring (`lib/LogRing`, `main/logtee.*`). Unit tests 106/106 (new: `test_settings` 10, `test_logring` 9). **S1–S3 pass:** gap 2500 and volume 35 kept across a reset, jitter and forceWp back to off; out-of-range values refused with plain-language errors; `log` shows `console`, `evt` and `sys` lines. **T2–T9 pass** (T5: only cyl 40 head 0, sectors 0 and 3 changed). **L1:** 178 reads, worst reply 28.1 ms (baseline 28.2 ms), 0 timeouts, 0 corrupt streams; again with `opt trace all` and console `log 200`/`get`/`stats` every 8 s: 175 reads, worst reply 28.3 ms, no lines dropped. 0.28 keeps `log`'s own output out of the ring and orders `help` by group. |
| 0.29–0.31 | 26 Nov 2026 | Wi-Fi (`main/net.*`, `main/net_dns.*`, `lib/IpAllowlist`, `lib/WebUtil`), BOOT 10 s, masked command echo. Unit tests 125/125 (new: `test_ipallowlist` 9, `test_webutil` 7; `test_diskset` +2, `test_settings` +1). Image 1.2 MB (60 % of the slot free). **N3 pass:** wrong password → `Wrong password`, setup network back after 30 s (also at boot). **N2 pass** on EDNEY (mesh, 802.11r): joined in ~2 s (boot: 7.7 s) as 10.0.0.221; `ping amigadrive.local` answers; SNTP set the clock within seconds; the setup network turned off 60 s after a console join, and never came on after a reboot; the password shows as `********` in the echo and `log`. **N5 pass:** `ip` IPv4 only; `ping -6 amigadrive.local` finds no host. **N6 pass.** `wifi scan` lists 5 networks, strongest first; `wifi ap on/off`, `wifi forget` behave. 0.30: 802.11r on (EDNEY advertises FT-PSK: without it the driver warned on every scan); driver log limited to warnings. 0.31: a join cancels a pending settings re-join (two joins were started). **L1** setup mode + 14 scans: worst reply 29.7 ms, 0 corrupt. **L1-W fails:** connected + scans + ping: 1 corrupt stream (one 64-byte packet missing) in 75 s; ping only: 0 in 120 s; scans only: 4 in 120 s. |
| 0.32–0.33 | 26 Nov 2026 | Bulk/EP0 IN enabled with NAK set, NAK cleared after the FIFO fill: 0.32 doesn't enumerate; 0.33 (bulk only) never sends a reply. Dropped. |
| 0.34 | 26 Nov 2026 | FIFO loops in IRAM. 200 s with 50 scans: 66 MB, 0 corrupt. L2-W 900 s with 230 scans: 294 MB, **1 corrupt** (two consecutive packets). UART flood (412 KB console output, no scans) 200 s: 0 corrupt. |
| 0.35 | 26 Nov 2026 | Endpoint enable + fill in one IRAM critical section; `wifi scantest <s>`. L2-W 1,800 s, 623 scans: 591 MB, **34 corrupt** (64, 512 bytes missing, …), worst reply 131 ms. |
| 0.36 | 26 Nov 2026 | Counts CLEAR_FEATURE(ENDPOINT_HALT) (`usb`). L2-W 300 s + 900 s (412 scans): 391 MB, **0 corrupt**, worst reply 40.8 ms, 0 pipe resets. Then 600 s with drive scans and the PC's TP-Link USB Wi-Fi adapter scanning every 3 s on the same root hub: 197 MB, 0 corrupt. |
