# Retro Amiga Drive – Firmware design

The drive is an ESP32-S3 N16R8 that presents itself to an Amiga emulator as a **Greaseweazle USB floppy controller with one drive attached**. WinUAE (Windows) and Amiberry (Linux/macOS) use it through their built-in **FloppyBridge** plugin, with board type Greaseweazle. The Amiga sees an ordinary floppy drive: it reads and writes tracks, and it sees real disk changes, with no hotkeys or emulator reconfiguration.

[greaseweazle-protocol.md](greaseweazle-protocol.md) has the protocol details, what FloppyBridge and the `gw` tools send, and the decisions behind the emulation (§6). Paths in this document are relative to `firmware/`.

## 1. Principles
- **Emulate Greaseweazle exactly.** Deviate only where there is no compatibility risk and a gain in performance or robustness. Every deviation is listed in the protocol doc §6.
- **Work with FloppyBridge's defaults:** COM-port auto-detect, cable Drive A, density Auto. A locked-down Amiberry may not allow these to be changed.
- **Never block the USB protocol on flash.** FloppyBridge waits at most 2.2 s for a reply. LittleFS rewrites the rest of a file on a mid-file write, which takes 5–8 s for an 880 KB image.
- **`lib/` is plain C++17,** with no ESP-IDF dependencies, so it is unit-tested on the PC. Hardware sits behind small interfaces (`gw::Transport`, `gw::Drive`, `gw::Platform`) implemented in `main/`.

## 2. Behaviour

**Collections.** A collection (the console's "disk set") holds up to 10 disks of the library, numbered 1..N (§3). At power-up the first collection goes in (setting `drive.startup`: the first, the last used, or none).

| Event | Behaviour |
|---|---|
| Console `insert <set> [disk]`, or the web page | Eject any disk. Insert disk 1 of the set (or the disk given), after the eject gap if a disk was in. The disk number is the last word if it is a number and the whole text isn't itself a set name (a set may be called `Lemmings 2`). |
| BOOT pressed (GPIO0), disk k of N in | Eject disk k. Hold "no disk" for the eject gap (default 1500 ms). Insert disk k+1, or disk 1 after disk N. With N = 1 the same disk goes back in (a forced disk change). Presses during the gap advance the pending disk. |
| BOOT held 1.5 s, console `remove`, or Eject on the web page | Eject; the drive stays empty. |
| BOOT held 10 s | The setup network comes on (§11). The disk was already removed at 1.5 s. The saved Wi-Fi network is kept for a restart or `wifi join`. |
| BOOT pressed, no set | Ignored (console message). |
| The logo touched briefly (§18; once calibrated) | As BOOT pressed. Held 1.5 s: nothing, or eject (`touch.hold`). Ignored for 2 s around a tag arriving or leaving. |
| A printed floppy's RFID tag put on the drive | Its collection goes in at the tag's disk (`rfid.onArrive`), as an insert would; nothing if that disk is already in. An unknown tag only offers to link it (§16). |
| The tag taken away (gone for `rfid.removeMs`, 1.5 s) | Eject (`rfid.onLeave`), but only if the collection in the drive is the one that tag put in; a disk put in another way stays. |

The eject gap (setting `drive.gapMs`, 300–10000 ms) must exceed FloppyBridge's 500 ms poll, or a swap can go unseen; the console warns below 1000 ms. GPIO0 is a strapping pin: holding it during reset enters the ROM bootloader.

**The emulated drive behaves like a real PC drive:**
- **Disk change (pin 34, active low):** latched at power-up and on every eject. Cleared only by a step pulse while a disk is present (seek, recalibration, or Greaseweazle's `NoClickStep`). FloppyBridge polls this line.
- **No disk:** index-terminated reads fail at once with `NoIndex`. TRK0 (pin 26) and write-protect (pin 28) still answer.
- **Write protect:** `builtin:` and `embedded:` images are always protected, because they live in program flash. Files are writable unless marked `!`. WriteFlux/EraseFlux on a protected disk return `Wrprot`. With no disk, write-protect reads as protected.
- **Timing:** step delay, settle, motor spin-up and the 10 s watchdog are honoured as on a real Greaseweazle. Flux is streamed as fast as USB allows; hosts work in sample ticks, not wall-clock time.

## 3. Collections and the library

The **library** (`lib/Library`, `main/library_store.*`) holds the user's **disks**, **collections** (the console's "disk sets") and, later, RFID **tags**. It lives in PSRAM and is saved as an **append-only journal of JSON lines** in internal storage, `/db/library.jsonl`, always internal whatever the image storage (decision D9; no SQLite).

**Records** (one JSON object per line; empty fields are left out):
```jsonc
{"t":"meta","v":1,"next":{"d":12,"c":4}}                       // first line: format version, id counters
{"t":"disk","id":"d42","name":"Lemmings (Disk 1)","title":"Lemmings","notes":"","keywords":["puzzle"],
 "path":"/images/Lemmings.adf","bytes":901120,"hd":false,"crc32":"1a2b3c4d","sha1":"…","volume":"Lemmings",
 "dos":"OFS","readOnly":false,"system":false,"publisher":"","year":1991,
 "catalogue":{"id":"130819","disk":1,"of":2},"catalogueNone":false,   // the catalogue title this file is (§15)
 "added":"2026-11-24T10:00:00Z","updated":"…","trashed":"…"}   // trashed: only while in the Trashcan
{"t":"coll","id":"c7","name":"lemmings","title":"Lemmings","notes":"","disks":["d42","d43"],
 "label":"sd:/amiga/labels/lemmings/lemmings-label.jpg",       // the label picture (§17), "" for none
 "order":3,"catalogueId":"130819","added":"…","updated":"…","lastInserted":"…","trashed":"…"}
{"t":"tag","uid":"04A1B2C3D4E580","coll":"c7","disk":1,"nickname":"","lastSeen":"…"}
{"t":"del","kind":"disk","id":"d42"}                           // deleted for good
```
- **Labels are per collection** (§17): `coll.label` is its picture's path, changed only by `setCollectionLabel()` (an edit of the collection keeps it). The older `disk.label` and `coll.cover` fields are no longer used; they stay in the format, ignored, so older journals load.
- **Ids** are `d<n>` and `c<n>` from counters that never go back, so an id is never reused. Times are ISO 8601 UTC, empty while the clock isn't set.
- **Disk paths:** `/images/<collection>/<file>` (LittleFS, from `data/images/`; see "Where files live" below), `sd:/<path>` (the SD card, §14), `builtin:<name>` (TEST_A–D, compiled into the firmware: `include/builtin_media.h`, generated by `tools/make_test_media.py`), `embedded:<name>` (an ADF from `diskimages/`, linked into the firmware; naming rule in `main/CMakeLists.txt`). `builtin:` and `embedded:` disks are **system disks**: always write-protected, never deleted, and added for every image the firmware has (at every start, so new firmware brings its disks).
- **Validation** (plain-language errors): names 1–64 characters with no control characters or commas (a comma would break the `disks.txt` export); collection names unique, case-insensitively, among collections not in the Trashcan; a collection holds 1–10 disks, each one known, and a disk newly added to it must not be in the Trashcan; one live disk per file; titles and publisher ≤ 128 characters, notes ≤ 2000, ≤ 20 keywords of ≤ 32; year 1970–2100; tag UIDs of 4, 7 or 10 bytes; catalogue IDs 1–128 bytes with no control characters, a disk's catalogue disk 1–24 of 0–20 (0 = unknown). Catalogue IDs are kept whether or not the catalogue is installed (§15).
- **Writes** are validated, appended (open, write, `fflush`, `fsync`, close: cheap on LittleFS), and only then applied in memory, so memory and journal always agree. The library mutex is held for the append, never the media lock; the web routes that write are `ASYNC`. After each change media gets the new collections (`media::setSets`, no I/O) and the `library` state's `rev` goes up.
- **Replay** at boot: later lines win. A malformed line is skipped, counted and logged with its line number; after a power cut the expected case is a torn last line. Then the journal is rewritten at once, so the next append doesn't land on the torn line. A journal of a newer format is refused with a plain message: the library stays empty, writes are refused and the file is left as it is.
- **Compaction:** when the journal passes twice its live size plus 16 KB, the storage task rewrites it in its spare time (`library compact` does it now): the records go to `library.jsonl.new`, which is renamed over the journal (atomic on LittleFS). The library lock is held only for the snapshot and the swap; lines appended meanwhile go to both files. Trashed records are kept.
- **A fresh drive** (no journal, e.g. after `spiffs-flash`): `/disks.txt` (or, without one, the firmware's built-in list) is imported, the system disks and every other image in `/images` are added, and the result is written as a new journal; `/disks.txt` is renamed `/disks.txt.imported`. **`spiffs-flash` therefore erases the library**, as it always erased disks the Amiga wrote to.
- **Background checks:** in the storage task's spare time, one disk at a time, the drive reads each image whose checks are missing or out of date (it was saved since) and records its size, CRC32 and SHA-1 (`lib/AdfFormat`), and the volume name and DOS type (from its boot and root blocks). It gives way at once when a load or save is queued or the Trashcan needs the file, and skips the disk in the drive while its RAM copy differs from the file.
- **Catalogue recognition** (§15): the same check looks the new CRC32 up in the catalogue; **exactly one** title → the disk's `catalogue` link (title ID, disk n of N) is set in the same journal line, unless it already has one or the user cleared it (`catalogueNone`). Several (a pack) → nothing; the API lists them as candidates. Disks checked before the catalogue was there are looked up once per CRC32 per boot in the storage task's spare time. The link records what the disk is, so it stays when the Amiga's writes change the file.
- **Runtime flags** (not saved): `missing` (the file isn't there: checked at boot, after changes, by `library rescan`, and for the SD card's disks whenever the card is mounted or unmounted), `inserted`, and how many collections use a disk.

**Collections in the drive.** `toSets()` turns the collections, in order (`order`, then name), into the `diskset` list media uses; each set carries its collection id. Media keeps the inserted collection by id when the list changes: renamed or reordered, the disk stays in (its numbers remapped, with no disk change); if the collection is gone, can't be used, or no longer holds the inserted disk, the disk is ejected with a console line saying why. A disk's write protection follows its record at once.
- **Quick insert:** one disk on its own (`POST /api/disks/{id}/insert`) goes in as a transient set `(quick) <name>` (id `quick`), not saved, dropped by the next insert or eject.
- **`drive.startup`** (`first`, `last`, `none`): `last` uses the NVS key `drive.lastColl`, written only when the collection in the drive changes; the collection's `lastInserted` is updated then too. Either way the drive takes the first suitable collection **whose disks are all there**: one on the SD card is skipped while the card is out (the SD card is mounted before the library loads), with a console line naming it. The shipped list's first collection, `dpaint`, is on the card.

**Trashcan.** Deleting a disk moves its file to `<id>-<file>` in the Trashcan folder of the same volume (a rename: `/trash/` internally, `sd:<sd.root>/trash/` on the SD card) and marks the record `trashed`; a disk on the SD card can't be trashed, put back or deleted while the card is out; collections that use it list it as in the Trashcan and can't be inserted (`SetDef::blocked`) until it's put back or removed from them. A disk in the drive, or in the collection in the drive, can't be deleted ("Eject it first"). Deleting a collection only marks it; one in the drive is ejected. Putting a disk back moves its file back, as `<name> (restored).adf` if the name is taken; a collection whose name is taken comes back as `<name> (restored)`. Emptying deletes the files and the records. The background checks hold a file mutex while they have a file open: esp_littlefs refuses to rename or delete an open file.

**`disks.txt`** is now an import and export format (`library export`, `GET /api/library/export`, `POST /api/library/import`):
```
# name,disk1[,disk2...]     up to 10 disks
dpaint,sd:/amiga/images/dpaint/dp5.2_1.adf,sd:/amiga/images/dpaint/dp5.2_2.adf,sd:/amiga/images/dpaint/dp5.2_3.adf,sd:/amiga/images/dpaint/dp5.2_4.adf
gamea,builtin:test_a.adf
savetest,!/images/savetest/test_b.adf
```
- One line per collection; `!` marks a read-only disk. Names are case-insensitive and may contain spaces.
- Import adds a disk per new path (read-only for `!`) and a collection per line, in order; a line whose name exists replaces that collection's disks. Problems (bad path, too many disks, a line with no usable disks) are reported with their line number and skipped.

**Images:** plain `.adf` only, 880 KB (DD) or 1.76 MB (HD). Disks are stored as AmigaDOS sectors, not flux, so only AmigaDOS-format tracks survive a write.

**Where files live: `images/<collection>/<file>`** on both volumes (`/images/…` in the drive's memory, `sd:<sd.root>/images/…` on the card), so a card can be filled on a PC, a folder per game or program. A disk in no collection lives in `images/` itself.
- **One collection per file disk.** A file disk's *home* is the oldest collection (lowest id) not in the Trashcan that holds it, else the oldest in the Trashcan (so trashing a collection moves nothing); its file belongs in that collection's folder (`Library::placeFor`). Putting a file disk that another collection already holds into a collection **copies** it (`libstore::putCollection`: a new disk with the same details, its file read back and checked), and the copy goes in instead; the API reply says how many (`copied`). Built-in disks have no files and may be in any number of collections. Older libraries' shared file disks are copied the same way in the storage task's spare time.
- **Folder names** (`Library::folders`): the collection's name made safe for FAT (`storepath::safeFolderName`: no `/ \ : * ? " < > |`, commas or control characters, the ends trimmed of spaces and dots, ≤ 100 bytes, `CON`/`NUL`/`COM1`… get a `_`), unique case-insensitively (collections not in the Trashcan first, by id; a clash gets ` (<id>)`).
- **Placement:** after any change (a new collection, a rename, a disk taken out of its collection, a collection deleted for good, a move between volumes) the storage task moves one file per spare moment to where it belongs, renames the record's path, and removes folders left empty. Never a disk of the collection in the drive: media follows the inserted disk by its path, so those wait until the collection is out (Deluxe Paint, inserted at power-up, moves when another collection goes in). On the SD card a folder that differs only in case counts as the right one (FAT doesn't tell case apart). Existing flat libraries migrate this way on their first start.
- **Files copied in on a PC are imported by themselves** (`libstore` scan, in the storage task's spare time): at power-up, whenever the card is mounted, and on **Rescan storage**. The task walks both images folders (4 deep) for `.adf` files no disk uses (not `._*` Mac shadows), reads one per spare moment (CRC32, volume, DOS type, catalogue titles; a queued load or save goes first), then: a file with the CRC32 and size of a disk whose file is **missing** becomes that disk's file again (moved on the PC: relinked, its collections keep it); a file in `images/` becomes a disk without a collection; the files of a folder go to the collection whose folder it is (up to 10 disks), or make a new collection named after the folder (title and catalogue link when the catalogue agrees on every disk), in disk order ("Disk 2 of 3" in the name, or the catalogue), then by name. New disks are named after their files (DiskName). A toast says what was added ("Added 2 disks, and the collection Lemmings.").

**Adding disks** (`main/api_upload.cpp`, the Library page; [web-api.md](web-api.md) §8):
- **Uploads** (`POST /api/disks/upload?name=…`): the raw ADF is the request body. The size is checked before anything is read (880 KB or 1.76 MB; a refused body up to 2 MB is still read and dropped, so the browser gets the answer), then where it goes (`location` or `storage.images`) and the free space. The body goes into a **PSRAM buffer** (one upload or blank disk at a time), with CRC32 and SHA-1 computed as it arrives; then the duplicate check (a live disk with the same SHA-1 → `409 duplicate`, unless `allowDuplicate=1`), the volume name and DOS type from the buffer, and only then one sequential write: `<dir>/<name>.part` in 32 KB pieces, `fsync`, rename (`libstore::addImage`). The record gets everything at once (checks included, so the background check skips it). A failed write deletes the part file; a failed record deletes the file.
- **File names** (`storepath::safeImageName`): the given name without `/ \ : * ? " < > |` (FAT), commas (the `disks.txt` format) and control characters, spaces collapsed, the ends trimmed of spaces and dots, `.adf`/`.adz`/`.adf.gz` taken off, cut at a character boundary to 120 bytes with `.adf`; a taken name becomes `x (2).adf`, `x (3).adf`… The record's name is the file's stem (`Library::cleanName`).
- **What the name says** (`lib/Library` `DiskName.h`, `parseDiskName`): TOSEC (`Title v1.2 (1990)(Publisher)(Disk 1 of 3)[cr X]`: title, year, publisher, disk n of N), `(Disk 2)`, `(1 of 3)`, `[1/3]`, `- Disk 1`, `_Disk1`, `disk 1 of 2`, `_d1`, `-1`/`_1` (one digit only, so "F-16" and "Lemmings 2" stay titles); otherwise the name with `_` as spaces and the `(…)`/`[…]` tags dropped. The browser has the same rules (`web/core/diskname.js`); both are checked against `test/test_library/disk_names.json`.
- **Naming a new disk:** the catalogue link is the user's choice (`catalogueId`, `catalogueDisk`, `catalogueOf`) or, without one, the one title holding a disk with this CRC32; the title is the user's (`title`), else the catalogue's, else the name's; publisher and year from the name, else from the catalogue.
- **Recognition in the browser** (before the upload): the CRC32 (`GET /api/catalogue/lookup`): one title → shown and sent with the upload; several (a pack) → a choice, or "None of these"; none → the name's title and disk, then the ADF's volume name (the root block, 880 on DD and 1760 on HD: length at +0x1B0, name at +0x1B1), pre-fill a catalogue search the user confirms ("What's this?"), never a silent pick. A choice made after the upload changes the disk's link (`PATCH`).
- **Collections from new disks:** grouped by catalogue title first (named after it, disks in disk order, with the library's other disks of that title, the missing disk numbers named), then by the name's title where it says "of N" or several share it; single disks can become one-disk collections. The user edits the names and the order before anything is made.
- **Blank disks** (`POST /api/disks/blank`, `adffmt::formatAdf`): the boot block `DOS` + type (OFS by default: Kickstart 1.3 can't read FFS floppies; FFS and the international variants on request), the root block's number at long 2, a zeroed body and **no boot checksum** (not bootable, as Workbench's Format leaves it); the root block in the middle of the disk (hash table size 72, name, the three dates, bitmap flag and pointer, checksum); one bitmap block after it with every block free except the root and the bitmap (DD: 1756 free, HD: 3516). Written as an upload is.
- **Rescan** (`POST /api/storage/rescan`): asks the storage task for the scan and import above now; `GET /api/storage/rescan` gives its progress and the last report (each file's outcome, the collections made or grown, the disks still missing). Progress comes as `job` messages. `POST /api/disks/import` adds named files as disks without a collection. This is the fast way to add hundreds of disks: copy them onto the card on a PC, a folder per collection.
- **Downloads** (`GET /api/disks/{id}/image`): the disk in the drive comes from its RAM copy, a block at a time (the media lock per block, never across a send; a disk change ends the download), so it holds the Amiga's latest writes; others stream from the file (an SD file under `sdcard::Busy`).
- **Speed** (0.90, home Wi-Fi): receiving runs at about 0.6 MB/s; writing an 880 KB image takes about 0.9 s on the SD card but **about 10.6 s** in internal flash (LittleFS erases 4 KB sectors). USB replies stay well inside FloppyBridge's limit during either (TEST_PLAN L1-Up), so uploads don't wait for the emulator to be idle.

## 4. Architecture

| Module | Role |
|---|---|
| `main/gw_device.*` | The protocol task (core 0, priority 3), which owns USB; the USB identity; the media adapter |
| `lib/GwUsb` | USB device core (enumeration, descriptors, CDC-ACM requests including the 10000-baud "clear comms") and the byte-stream link the protocol uses: a port of the Greaseweazle firmware's own USB stack |
| `main/usb_dwc2.*` | The ESP32-S3's USB OTG controller (Synopsys DWC2, Full Speed, internal PHY), polled: a port of Greaseweazle's `hw_dwc_otg.c` |
| `lib/GwProtocol` | The Greaseweazle device: command parser, every command, seek/settle/motor/watchdog timing, ReadFlux streaming with a time-based rotation phase, WriteFlux decoding, disk-change latch via `Drive` |
| `lib/AmigaMfm` | AmigaDOS MFM track encode/decode, the PLL, the Greaseweazle flux byte codec and stream generator, and the AmigaDOS directory reader (`adf`) |
| `main/media.*` | Storage, the collections the drive can insert (from the library), the inserted image and its PSRAM copy, the storage task, the disk changer, quick insert |
| `lib/DiskSet` | `disks.txt` parser, the changer state machine (eject gap, disk-change latch, remapping when the list changes), the button debouncer |
| `lib/Library`, `lib/AdfFormat`, `main/library_store.*`, `main/api_upload.cpp` | The library (§3): records, validation, journal replay and compaction, search, collections as disk sets, `disks.txt` import/export, what a file name says; CRC32, SHA-1 and blank formatted disks; new image files (uploads, blank disks), the storage rescan and import, downloads; the journal file, the Trashcan's files, the background checks, `drive.startup`, the `coll`/`disk`/`trash`/`library` commands |
| `lib/AmigaDb`, `main/catalogue.*`, `main/api_catalogue.cpp` | The software catalogue (§15): the reader of the read-only `amigadb` partition, mapped for each use; the boot-time CRC check, the `catalogue` command, state provider and API |
| `main/sdcard.*` | The microSD card (§14): SPI2 bus, mount and unmount, presence polling, `sdcard::Busy`, format, speed test, the `sd` command and state provider |
| `lib/StoragePaths`, `main/storage.*`, `main/api_storage.cpp` | The two volumes' path scheme (`/…` internal, `sd:/…` the card), track rounding, the removal debouncer; path resolution, where new files go, the move jobs, the `storage` command; the storage API and the Storage page |
| `lib/Rc522`, `lib/RfidTracker`, `main/rfid.*`, `main/api_rfid.cpp` | RFID (§16): the MFRC522 driver (UIDs only), arrived/left from the polls; the reader on SPI3, its polling task, what tags do, simulation, the `rfid` command; the tags API, the `rfid` state provider and the RFID Tags page |
| `lib/LabelPrompt`, `main/label_store.*`, `main/label_gen.*`, `main/api_labels.cpp` | Labels (§17): the label prompt from the user's brief and the collection; the label pictures as files (placed with their collection's folder, imported when copied in, moved between volumes); the OpenAI client job; the labels API and the Labels page |
| `main/pins.*` | The GPIO allocation (§10), and the idle levels for peripherals whose driver doesn't exist yet |
| `main/button.*`, `main/status_led.*` | BOOT button (GPIO driver); WS2812 status LED on GPIO48 (`led_strip`, RMT) |
| `lib/TouchKey`, `main/touch_logo.*`, `main/activity_led.*`, `main/api_touch.cpp` | The front panel (§18): tap/hold/stuck, lockout and calibration maths; the touch sensor and what touches do; the red drive light; their API and state providers |
| `lib/EventLog`, `main/drive_log.*`, `main/sound.*` | Event types, log lines, counters; the event queue and `stats`; the sound settings and the `soundEvent()` hook |
| `lib/JsonAlloc` | `JsonDoc`: every JSON document, with the allocator `main/` sets (PSRAM) |
| `lib/Settings`, `main/settings_nvs.*` | The settings registry (§8): schema, validation, JSON in and out; saved in NVS |
| `main/console.*`, `main/drive_cmds.*` | The console command registry and the generic commands (`help`, `get`, `set`, `reset`, `log`); the drive and storage commands (`status`, `insert`, `adf`, `opt`, `ls`, ...) |
| `lib/LogRing`, `main/logtee.*` | The log ring (§8): console, `[evt]` and ESP-IDF log lines in 64 KB of PSRAM |
| `main/net.*`, `main/net_dns.*` | Wi-Fi (§11): the setup network, joining, fallback, mDNS, SNTP, the `wifi`/`net`/`ip` commands; the captive DNS task |
| `lib/IpAllowlist`, `lib/WebUtil` | Who may open the admin page (§11); the captive DNS reply builder (`DnsReply.h`); URL, query and route parsing, the Host/Origin guard, ETags and UTF-8 cleanup for the web server (`WebUtil.h`) |
| `main/web.*`, `main/web_ws.*`, `main/webui.*`, `main/api_*.cpp` | The admin web server (§12): guards, routing, web workers, the packed web UI; the WebSocket hub and state providers; the menu manifest; the JSON API handlers |
| `main/main.cpp` | Wiring, `app_main` (starts task `main` on core 1: console line reader, button, touch logo, changer, LEDs) |
| `main/app.h`, `main/uart_console.cpp` | Platform helpers (`millis`, `delay`, string helpers), `console::Out` (where command output goes) and `CONSOLE` on UART0 (115200 baud) through the ESP-IDF UART driver. The firmware is plain ESP-IDF; there is no Arduino layer. |

**USB identity** (protocol doc §6): VID:PID 1209:4D69 (Greaseweazle's own), product string `Greaseweazle`, manufacturer `Retro Amiga Drive`, serial `GW` + chip MAC, device release 1.00, GetInfo = V4.1, firmware 1.8, `sample_freq` 24 MHz. The VID:PID belongs to the Greaseweazle project; it was approved for this project on 22 Nov 2026 and must be revisited before any distribution.

**USB:**
- **No TinyUSB.** The stack is a port of the Greaseweazle firmware's own (Unlicense): `lib/GwUsb` (plain C++, host-tested) and `main/usb_dwc2.*` (the controller). The descriptors are Greaseweazle's: one non-composite CDC-ACM function (device class 2), notification endpoint 0x81, bulk 0x02 OUT and 0x83 IN, 64 bytes, Full Speed. Windows binds its built-in `usbser` driver.
- **One task owns USB.** The protocol task polls the controller, runs the protocol, and keeps polling while the protocol waits out a mechanical delay (step, settle, motor). The controller's interrupt only wakes that task, and masks itself until the task has looked. Nothing else may touch USB; there are no cross-task or cross-core races.
- **Link:** IN data goes through a 4 KB ring. The endpoint descriptor's MPS remains 64, but **from 0.49 the payload limit is 63**, making each packet short and completing its host USB read immediately. This is an explicit packet-pattern deviation from real Greaseweazle; the CDC serial byte stream, descriptors and protocol bytes are unchanged. It targets the Windows cancellation of partly filled bulk reads (GitHub #1; protocol doc §6.1), which fixed delays did not reliably prevent. There are no inserted pacing gaps in this mode. The ACK is still its own short packet, and a pending flush backpressures later writes. Ending on an exact multiple of 63 needs no extra ZLP because the last packet is already short. Full 64-byte packets, batching and 4 KB timing guards remain available for diagnostic comparison (`usb packet`, `usb batch`, `usb pace`), applied by the USB task alone. A short packet, bus reset or output cancellation restarts the timing budget; recovery reloads do not advance it. OUT packets remain in the controller queue until consumed, with NAK backpressure when full. Ordinary/stalled-reader integrity checks and a loaded 30-minute soak pass, with measured body throughput 2.4% higher than full-64 / 1.25 ms pacing (TEST_PLAN).
- **Saved packet size (0.52):** `usb.packet` is an advanced, persistent enum setting (`63` default, or `64`). `usb packet <63|64>` saves through the settings registry/NVS and queues the change for the USB task; `set usb.packet <63|64>` uses the same path. Settings are loaded before task startup, and the USB task applies the saved payload limit before connecting the controller. The descriptor MPS remains 64. `reset usb.packet` erases the override and restores 63. Change it with the emulator closed. Full-64 remains a compatibility fallback; it does not repair the Windows cancellation path. Pacing and batch controls remain temporary diagnostics.
- **Clear comms** (SET_LINE_CODING to 10000 baud) or a bus reset: the link stops reading from the controller until the protocol has reset, so nothing the host sends afterwards is lost or read early; the reset then drops queued input and output and frees an IN transfer that a departed host never collected.
- **Bus reset:** as Greaseweazle, also stops the motors and deselects.
- **Host stalls (3 s):** if the host takes none of the output (a reply or a stream) for 3 s, or sends none of a WriteFlux's or SinkBytes' data for 3 s, the protocol drops the output (or abandons the write; nothing reaches the disk), logs ABANDONED, and waits for a command. An emulator that quits mid-read or mid-write and is started again more than 3 s later gets a clean session, although FloppyBridge never sends clear comms. A real Greaseweazle waits forever (protocol doc §6).
- **Host presence:** DTR from SET_CONTROL_LINE_STATE is recorded (no effect on the protocol). "Emulator connected" = DTR raised and a command within 5 s (FloppyBridge on Linux/macOS leaves DTR raised after closing). Console `status` shows it.
- **Endpoint halt:** CLEAR_FEATURE(ENDPOINT_HALT) and GET_STATUS(interface/endpoint) are answered (Greaseweazle STALLs them).
- **FIFO RAM:** `GHWCFG3` reports 200 words; the top 56 of the 256 lines belong to the endpoint-information area unless `GDFIFOCFG` is reprogrammed. The driver sizes its FIFOs from `GHWCFG3` (RX 56 words, EP0–2 16 each, bulk IN 96).
- **FIFO access is atomic.** A packet is written to a TX FIFO, or popped from the RX FIFO, inside a critical section, and the interrupt handler masks the USB interrupt at the CPU's interrupt controller rather than touching the USB controller. The DWC2 programming guide forbids other controller accesses in the middle of a FIFO packet; before this rule was kept, streams were now and then corrupted or stopped (protocol doc §6.1).
- **The FIFO code runs from IRAM** (`read_packet`, `start_in`: transfer size, endpoint enable and fill in one critical section), so the two cores' shared instruction cache can't stall a packet part-way. Retained as hardening from the packet-loss investigation; it was not established as that bug's fix. The captured loss was in Windows CDC cancellation, resolved for the default configuration by 63-byte payloads; see the [resolution](usb-packet-loss.md).
- **Safety nets:** before a bulk IN packet is loaded, words left in its FIFO are flushed (they would corrupt the stream); a packet that the host has been polling for and not received for 20 ms is loaded again. Neither has triggered since FIFO access became atomic; `usb` counts both.
- The console's `usb` command shows the link, the protocol state, stalled control requests and the controller's registers (read by the protocol task, which alone touches USB).

## 5. Track engine
- **Encode:** standard AmigaDOS trackdisk layout. Track = cyl×2 + head; 11 sectors (DD) or 22 (HD). Each sector: two `0xAAAA` words and two `0x4489` syncs, then odd/even-encoded info long, label, header and data checksums, and 512 data bytes. MFM clock rules hold across all boundaries. Exactly one revolution: 100,000 cells (DD, 2 µs) or 200,000 (HD, 1 µs), with the index at bit 0.
- **Read:** the cached track's bits become flux intervals at 24 MHz (DD cell = 48 ticks, so every DD interval is one byte), with Index opcodes once per revolution. The read starts at a rotation phase taken from the clock, so every revolution is bit-identical and the index sits at the same bit. `opt jitter on` moves each transition by up to ±1 tick.
- **Write:** the whole WriteFlux stream is buffered in PSRAM, then decoded by a PLL (based on Greaseweazle's `track.py`: period adjust 5 %, phase adjust 60 %, clock ±10 %). Write precompensation is tolerated. Sector checksums are verified and the last valid copy of a sector wins. Only sectors whose contents changed are written to the image.

## 6. Storage and write persistence
- **Two volumes:** the drive's own memory (LittleFS on internal flash, paths `/…`) and the microSD card (FAT, paths `sd:/…`, §14). **Settings and the library always live in internal storage;** disk images (and, later, label art) can live on either. `storage::resolve()` maps a path to its VFS file (`/littlefs/…`, `/sd/…`) and volume; every module goes through it (`lib/StoragePaths`).
- **Where new files go:** settings `storage.images` and `storage.labels` (`auto`: the card while it's in, otherwise internal; `internal`; `sd`: refused with a plain message while the card is out). `storage::targetFor()`.
- **Moving images** between the volumes (`POST /api/disks/{id}/move`, Storage page "Move all…", console `storage move`): a background job in a `jobs` task created on demand (core 1, 6 KB internal stack: it writes flash). Each copies the file to `<dest>.part` in 32 KB pieces computing its CRC32, fsyncs, reads the copy back and compares it (and with the record's CRC32), renames it, points the library record at it, and only then deletes the original. Stopping leaves the original and deletes the part file. A disk in the drive, or in the collection in the drive, isn't moved (as for the Trashcan). Progress goes out as WebSocket `job` messages.
- **Flash layout** (`partitions.csv`): NVS 20 KB, OTA data 8 KB, two 3 MB app slots (`app0`, `app1`, for firmware updates with rollback; `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`), a 5.3 MB LittleFS partition named `spiffs` (0x550000 at 0x610000), the 4.6 MB software catalogue `amigadb` (0x490000 at 0xB60000, §15), 64 KB core dump at 0xFF0000. Changing the table erases LittleFS; it was last changed for the catalogue (firmware 0.84).
- **On insert,** an image file is read whole into PSRAM (about 260 ms for 880 KB internally, 430 ms from the SD card). While it loads, the drive reports no disk and keeps Disk Change latched.
- **Reads and writes** use the PSRAM copy, so WriteFlux replies in about 140 ms (under 600 ms even while a save is running).
- **Saving:** a storage task (core 1) saves the changed span to the file 1.5 s after the last write, and on eject. The USB protocol task never waits for flash or the card. Internally the file is opened, written and closed per save (LittleFS copies the rest of the file: seconds for 880 KB). On the SD card FAT writes in place: the storage task keeps the inserted image's file open from its first save to the eject, writes the changed span rounded out to whole tracks in one write, and fsyncs once per save (a 4-sector change: 14 ms; 884 sectors: 349 ms).
- **Power loss:** writes not yet saved are lost (the LED shows red 1% until they're saved; `status` shows unsaved sectors; `sync` saves now). LittleFS commits each save atomically, so a file is never left half-written. On FAT a power cut during a save can leave a track half-written; the save window is milliseconds.
- **Internal storage layout:** `/images/<collection>/` (disk images, §3), `/db/library.jsonl` (the library, §3), `/trash/` (files of disks in the Trashcan), `/disks.txt.imported` (the list a fresh library came from). From `data/` it gets only the firmware's test images (`test_a`, `test_b`); Deluxe Paint lives on the SD card (`sd:/amiga/images/dpaint/dp5.2_1..4.adf`; `firmware/sdcard/` is a git-ignored mirror of what goes onto a fresh card). The writable test disks (`/images/filea/test_a.adf`, `/images/savetest/test_b.adf`; `seed` finds them wherever the library moved them) are created on a fresh drive only, so they stay on the SD card if moved there; a copy of the wrong size is repaired at boot, and `seed force` restores them.
- **The storage task's spare time** (nothing queued, checked every 100 ms) goes to the library: compaction when due, otherwise one disk's background check (§3).
- **Flash writes don't stall USB.** The code and read-only data run from PSRAM (`CONFIG_SPIRAM_XIP_FROM_PSRAM`: copied there at boot, about 1.45 MB of the 8 MB), so a flash write or erase no longer turns the cache off and the protocol task on core 0 keeps running. Measured with L1 while library edits, compactions and `seed force` (2 × 880 KB) ran for 60 s: worst reply 245.9 ms and 44 flux reads with the code in flash (0.72), **44.0 ms and 158 reads** from PSRAM (0.73), the same read rate as with no load. Flash auto-suspend would do the same without the PSRAM copy, but IDF supports it only on XM25xxD, GD25QxxE and FM25Q32 chips; this module's flash is a BOYA part.
  - **Mapping flash brings the stall back.** While any flash area is mapped (`esp_partition_mmap`, `spi_flash_mmap`) without `SPI_FLASH_MMAP_FLAG_BLOCKS_WRITE`, every flash write turns the cache off again; with the flag, flash writes wait until it is unmapped. So map a flash area only briefly and with the flag, or read it with `esp_partition_read`. Only the catalogue maps flash, for each use (§15).
- **LittleFS buffers** (each open file's caches, the lookahead) come from PSRAM (`CONFIG_LITTLEFS_MALLOC_STRATEGY_SPIRAM_PREFER`), falling back to internal RAM only if PSRAM is full.

## 7. Event log and sound hook
Every drive operation is posted as an event: select, motor, seek, head, read/write/erase flux, NoClickStep, disk change, eject, insert, button, reset, bus type, watchdog, comms reset, params, load, flush, abandoned, and an RFID tag arriving or leaving (`TAG IN`/`TAG OUT`: a = UID bytes, b = 1 simulated, detail = the UID; for future insert and eject sounds).
- Each post calls `soundEvent(type, a, b)` at once, in the task where it happened. It produces no output yet, and must stay cheap and non-blocking.
- Events go to a queue that the main loop prints as `[evt]` lines (setting `log.trace`, default off; `opt trace on|off|all`), for example `[evt] 12345 ms  SEEK 0->79 (79 steps, 3.0 ms/step)`. Seek and read events carry their start time and duration.
- **Listeners** (`eventlog::addListener`) see every event in the main loop, whatever the trace level: the web API raises its disk toasts there (never in the USB task).
- **Track map:** each read or write event stamps its track (cylinder × 2 + head); `eventlog::trackAges()` gives seconds since, for the web page's track map (state provider `tracks`, 1 s).
- `stats` shows the counters: steps in/out, direction changes, step rate, motor run time, the host's SetParams delays, reads/writes, loads and saves.

## 8. Console, settings and log

### Console (UART0, 115200 baud)
Commands are registered by the module that owns them (`console::add`, `main/console.h`): name, usage, a one-line help text, a plain-language tip for the web UI, a group (`drive`, `storage`, `network`, `settings`, `system`, `diagnostics`) and flags (`WEB`: offer it in the web UI; `DANGER`: ask first; `SLOW`: may take seconds). `help` is generated from the registry.
- **Secrets are masked** wherever a command line is echoed or logged: a command may give a `redact` function, and `console::redacted(line)` applies it. `set <secret key> …` and `wifi join <ssid> <password>` show `********`. The UART echo (`> …`, also in the log ring) uses it.
- `console::run(line, out)` runs one command at a time and writes to a `console::Out`: the UART console, or a string for the web.
- While a command runs for another `Out`, anything its task prints to `CONSOLE` (a module's own messages, such as `insert`'s "no disk set") goes to that `Out` too.
- Wrong arguments print `? usage: <command> <usage>`; an unknown command prints `? (type help)`.

| Command | Action |
|---|---|
| `help`, `status`, `disks`, `reload`, `ls [dir]` | Status: firmware version, the library's counts, set, disk k/N (and the disk going in, with the time left in the gap), the volume name, cylinder, head, motor, selected unit, disk change, write protect, unsaved sectors, last flux status, sample_freq. `disks` lists the collections with their ids; `reload` reads the library's journal again. |
| `coll [name\|id]`, `disk [id\|search]` | The collections, or one with its disks; a disk's record (file, size, volume, CRC32/SHA-1, collections), or a library search |
| `trash [empty]`, `library stats\|compact\|export\|rescan` | The Trashcan, or empty it; library counts and journal size, compact the journal now, print it as `disks.txt`, add image files in `/images` it lacks |
| `insert <set> [disk]`, `next`, `remove` | `next` = press BOOT; `remove` = hold BOOT |
| `adf` | Volume name, DOS type, free space and root directory of the inserted disk, from its PSRAM copy |
| `get [key\|group]`, `set <key> <value>`, `reset <key>` | Settings (below). Secrets show only `set`/`not set`. |
| `opt gap <ms>`, `opt wp on\|off`, `opt trace on\|off\|all`, `opt jitter on\|off` | Short forms of `set drive.gapMs`, `drive.forceWp`, `log.trace`, `drive.jitter`; each then prints `status` |
| `log [n]` | The last n lines of the log ring (default 20): sequence number, time, source, text |
| `stats`, `sync`, `newdisk <path>`, `seed [force]`, `bench file <path>` | Counters, save now, create an empty 880 KB image (`/images/…` or `sd:/…`; added to the library without a collection), restore the writable test disks (their checks are made again), file read speed. `ls sd:/…` lists the SD card. |
| `sd`, `sd test [MB]`, `sd speed`, `sd eject`, `sd mount`, `sd format FORMAT`, `sd simulate remove\|back\|other\|off` | The SD card (§14): its state; a read/write test (default 256 MB, in the background: progress and `sd test: PASS`/`FAIL` in the log); 4 MB speed; safely remove; mount again; format (erases it); simulate taking the card out (file operations and status polls fail), putting it back, another card going in (a different card id), for tests without touching the card |
| `catalogue`, `catalogue search <text> [limit]`, `catalogue lookup <crc>`, `catalogue entry <id>`, `catalogue verify`, `catalogue selftest`, `catalogue bench [seconds]` | The software catalogue (§15): status; title search; the titles of a disk CRC32; one title with its disks, images and link; the whole-file CRC check; the on-device checks (PASS/FAIL each); lookup and search timings (flash and PSRAM keys compared), or with seconds searches back to back in the background |
| `storage`, `storage move <disk id> sd\|internal`, `storage cancel <job>` | Both volumes' space, where new images go, the move jobs; move one disk's file (a background job) |
| `usb`; `usb packet <63\|64>` | USB diagnostics; select and save the compatibility payload size (default 63). `usb batch <1..6>` and `usb pace <0..2000\|legacy>` remain temporary diagnostics. |
| `wifi`, `wifi scan`, `wifi join <ssid> [pass]`, `wifi forget`, `wifi ap on\|off`, `net allow [add\|remove <range>\|reset]`, `ip` | Network (§11) |
| `rfid`, `rfid tags`, `rfid assign <uid> <collection> [disk]`, `rfid forget <uid>`, `rfid sim <uid>\|off` | RFID (§16): the reader and the tag on it; the linked tags; link a tag (the collection by name or id; the disk is the last word if it is a number); forget one; a simulated tag on the reader, or gone |
| `touch`, `touch watch [s]`, `touch cal idle\|touch\|save\|cancel`, `touch test on\|off`, `touch sim <delta> [ms]\|noise <pp>\|off`; `led [test]` | The front panel (§18): the touch logo's state, live readings, calibration, test mode, simulation; the drive light's state and flash test |
| `hw beep` | **Temporary** bring-up test (`main/hwtest.cpp`, to be replaced by the sound driver): a 3 s amplifier tone with a volume slide, ending `HWTEST beep PASS\|FAIL`; it returns its pins to `pins::idle()` (which leaves the SD card's and the RC522's pins alone once their drivers own them). The SD and RFID bring-up tests gave way to their drivers (`sd test`, `rfid`). |

### Settings
A module declares each setting once (`lib/Settings`) in its `begin()`: a key `group.name` of at most 15 characters, the type, default, range or options, a label, a plain-language tip and flags. The console, the web API and the web UI's forms all use the same registry. The registry refuses a setting without a label or tip, and a group without a title or tip (the web UI shows them); `main.cpp` prints every refusal once the modules have started and then stops at an `assert`, so a missing tip shows on the bench at once.
- **Labels, titles and tips are not copied.** `Def`, `Option` and `Group` hold them as `const char *`, so they must be string literals (or other text that lives as long as the registry). The firmware runs its constants from PSRAM; as `std::string` copies they took about 8 KB of internal RAM, and the option arrays (now allocated with the registry's nodes, in PSRAM) 4 KB more (0.108).
- **Types:** bool, int (range, step, unit), enum, string (minimum and maximum length, allowed characters), text, secret, list. A string or list setting may also have a `check` function, which can refuse a value or rewrite it into its canonical form (an IPv4 address; a range with its host bits cleared).
- **Validation** comes first and gives plain-language errors ("Eject gap must be between 300 and 10000 ms."). Then the value is saved, and the owning module's change callback runs (outside the registry lock). Setting an unchanged value writes nothing.
- **Stored in NVS** (namespace `ard`), one blob per setting under its own key; NVS commits each write atomically. `settings::begin()` initialises NVS, and erases it if its format is unusable.
- **Session** settings are not saved: they return to their default at every restart (test aids).
- **Secrets** (API keys, the Wi-Fi password) are never printed or sent: `get` and the JSON report only whether one is set. Setting one empty clears it.
- **JSON** (ArduinoJson 7): `toJson()` gives the groups and every setting with its schema and value; `fromJson()` applies `{key: value}` and reports unknown keys and errors.

| Key | Type | Default | Saved | What |
|---|---|---|---|---|
| `drive.gapMs` | int 300–10000 ms | 1500 | yes | Eject gap |
| `drive.startup` | first / last / none | first | yes | The collection inserted at power-up (`last`: NVS key `drive.lastColl`, kept by the library) |
| `drive.forceWp` | bool | off | session | Treat every disk as write-protected |
| `storage.images`, `storage.labels` | auto / internal / sd | auto | yes | Where new disk images / label pictures go (group `storage` "Storage") |
| `sd.mhz` | 10 / 20 / 40 | 40 | yes | The SD card's SPI clock (advanced; group `storage`). 40 is forced past what the card agrees to (§14); applied at once |
| `sd.root` | string 2–48, a path | `/amiga` | yes | The drive's folder on the card: `images/`, `labels/`, `trash/`, `backups/` are made in it on mount (advanced) |
| `drive.jitter` | bool | off | session | Read jitter (±1 tick) |
| `usb.packet` | 63 / 64 | 63 | yes | Bulk IN payload size; compatibility override, applied before USB connects at startup (advanced). |
| `log.trace` | off / on / all | off | yes | Drive operations as `[evt]` lines |
| `touch.*` (group `touch`), `leds.front` (group `leds`) | see §18 | | yes | The touch logo and the drive light |
| `sound.volume` | int 0–100 % | 60 | yes | Volume (nothing plays yet) |
| `sound.mute`; `sound.motor`, `sound.step`, `sound.insert`, `sound.eject` | bool | off; on | yes | Mute; per-sound switches |
| `wifi.ssid`, `wifi.pass` | string ≤ 32; secret ≤ 64 | "" | yes | The home network (group `wifi`) |
| `wifi.host` | string 1–32, `a-z 0-9 -` | `amigadrive` | yes | DHCP host name and mDNS name (`amigadrive.local`) |
| `wifi.ipMode`; `wifi.ip`, `wifi.mask`, `wifi.gw`, `wifi.dns` | dhcp / static; IPv4 or empty | dhcp; "" | yes | Fixed address (advanced) |
| `ap.ssid`, `ap.pass` | string 1–32; string 8–63 | `RetroAmigaDrive`, `retroamigadrive` | yes | The setup network (group `wifi`). The password is a plain string: its default is printed in the README. |
| `ap.mode`, `ap.channel` | auto / always; int 1–13 | auto; 6 | yes | When the setup network is on; its channel (advanced) |
| `net.allow` | list of IPv4 ranges | the RFC 1918 ranges | yes | Who may open the admin page (group `net`) |
| `time.zone` | enum of IANA names (24 zones) | `Pacific/Auckland` | yes | Mapped to a POSIX TZ rule (group `time`) |

Changing `wifi.ssid`, `wifi.pass` or the address settings re-joins 2 s after the last change; `ap.*` restarts the setup network; `wifi.host` applies at once.

`sound.cpp` caches the sound settings in atomics, so `soundEvent()`, which runs in the USB protocol task, never touches NVS.

### Log ring
Everything written to `CONSOLE`, every `[evt]` line and every ESP-IDF log line (through `esp_log_set_vprintf`) is also kept in a 64 KB ring in PSRAM (`lib/LogRing`, `main/logtee.*`), for the `log` command and the web UI. The UART shows everything as before.
- Each line has a sequence number (1, 2, 3, … with no gaps), the time in ms, a source (`console`, `evt`, `sys`, `web`) and a level (`E`/`W`/`I`/`D`/`V` for ESP-IDF lines). The oldest lines drop first; a reader asking for lines already dropped is told there is a gap.
- Console output is split into lines per task. The `log` command's own output is not copied into the ring.
- The ring's mutex is held only to copy a line. A line that can't get it within 20 ms is dropped from the ring (never from the UART), so the USB protocol task is never held up. ESP-IDF lines are formatted into one static buffer; a line that arrives while another task is using it is dropped from the ring.
- `logtee::onLine()` registers listeners (the web UI's live log); they run with the ring locked and may only copy.

## 9. Status LED (WS2812, GPIO48)
Updated every loop pass (~2 ms), with no hold time. (The front panel's red drive light is separate: §18.)

| Colour | Meaning |
|---|---|
| Red 2% | The host is writing |
| Green 2% | The host is reading |
| Red 1% | Written sectors not yet saved to flash |
| Blue 1% | Disk in, idle |
| Off | No disk |

## 10. Pins (ESP32-S3 N16R8)
All allocations are in `main/pins.h`; modules take their pins from there.

**Modules** (confirmed by the user, 27–28 Nov 2026):

| Module | Supply | Notes |
|---|---|---|
| microSD card module (SPI) | **3.3 V** | No card-detect pin (presence is polled, §14). SPI only. Test card: SL16G (16 GB SDHC, FAT32). |
| RC522 RFID reader (13.56 MHz, ISO 14443-A): **RC522 MINI** (MH-ET LIVE, 37.5 × 25 mm, right-angle header) | **3.3 V** (confirmed 29 Nov 2026) | VersionReg 0x92 (genuine MFRC522 v2.0). It sits under the disk in the mechanism module, antenna centred under a loaded disk's tag, ~12 mm away (`hardware/drive/drive_module_v2/`). |
| MAX98357A amplifier | to be confirmed with its driver | |

| Function | GPIO | Notes |
|---|---|---|
| BOOT button | 0 | Input, pull-up, active low. Strapping pin: held at reset, it enters the ROM bootloader. |
| Touch logo electrode | 1 | Touch channel 1 (§18). No pull-up or pull-down: the touch driver configures it; `pins::idle()` leaves it alone. |
| Drive light (red LED, no resistor) | 21 | Anode on the pin, cathode to GND. LEDC PWM, drive strength `GPIO_DRIVE_CAP_2` (never higher). Held low by `pins::idle()` until its driver takes it (`pins::claimActivityLed()`). |
| Status LED (WS2812) | 48 | 1 pixel, `led_strip` over RMT |
| I2S amplifier (MAX98357A) | LRC 42, BCLK 41, DOUT 40 | Bring-up test only (`hw beep`) |
| Amplifier shutdown (SD) | 39 | High = on, low = shutdown. Held **low** at boot until the sound driver exists. A GPIO high (3.3 V, above the 1.4 V threshold) also selects the **left** I2S channel only, so the sound driver puts its mono audio in the left slot (or both). |
| RFID (RC522), SPI3_HOST through the GPIO matrix, 4 MHz (≤ 10 MHz), mode 0 | SS 4, SCK 5, MOSI 6, MISO 7 | Driver `main/rfid.*` (§16). SS held **high** (deselected) at boot; the SPI driver owns it from then on. No DMA (2-byte transactions). |
| RFID IRQ | 15 | Input with pull-up, unused: the reader is polled. Reserved for a future low-power mode. |
| RFID RST | 16 | Held **low** (hard power-down) at boot; the RFID driver takes it over (`pins::claimRfid()`), pulses it at each init and holds it low while `rfid.enabled` is off |
| SD card, SPI2_HOST (FSPI), own bus | CS 10, MOSI 11, SCK 12, MISO 13 | Driver `main/sdcard.*` (§14). SPI at 40 MHz (`sd.mhz`; forced: the card won't enter high-speed mode over SPI). All four on their IO_MUX pins (no GPIO matrix), so the clock can reach 40 MHz. `quadwp_io_num` and `quadhd_io_num` = −1. MISO pulled up. CS held **high** at boot; the driver owns it from then on. No card-detect pin. |
| Native USB | D− 19, D+ 20 | Fixed in hardware (Greaseweazle emulation) |
| Console UART0 (via CH343) | TX 43, RX 44 | 115200 baud |

`pins::idle()` runs first in `setup()`. Before it, during reset and the ROM bootloader (~0.5 s), these pins float (so the drive light may glow faintly then: accepted). Not available: 26–32 (flash) and 33–37 (octal PSRAM). Free: 2, 8, 9, 14, 17, 18, 38, 47. GPIO14 is the only possible touch shield channel, so it is kept free of other uses where possible. Strapping pins 3, 45 and 46 are unused. GPIO 15/16 are the XTAL_32K pins; there is no 32 kHz crystal, so don't enable an RTC-crystal option. GPIO 39–42 are the JTAG pads, unused because JTAG would be over USB, and the native USB port runs our own stack.

## 11. Network (Wi-Fi, IPv4 only)
`main/net.*` drives ESP-IDF's `esp_wifi`/`esp_netif` directly. The drive works without a network: Wi-Fi starts last, and nothing on the USB path waits for it.

**Threads.** The Wi-Fi and IP event handlers run on ESP-IDF's default event loop task, which IDF pins to **core 0** (beside the protocol task) at a higher priority; they only queue the event. The `net` task (core 1, priority 2) owns the state machine and every `esp_wifi` call except the scan, and publishes a status copy under a mutex. The Wi-Fi task, lwIP, mDNS and the captive DNS task run on core 1; Wi-Fi's interrupt is allocated on core 1, because `net::begin()` runs in task `main` there.

| State | Entered when | Behaviour |
|---|---|---|
| setup | No saved network (`wifi.ssid` empty); `wifi forget`; BOOT held 10 s or `wifi ap on` (forced: the saved network is kept) | Setup network only, captive DNS on, mDNS off |
| joining | A network is saved (at boot, `wifi join`, a changed Wi-Fi setting, `wifi ap off`), or the connection drops | Station connecting, retried every 1.5 s. The setup network stays on if it was on. |
| connected | An IPv4 address (DHCP, or the fixed one) | mDNS and SNTP start. The setup network turns off at once after a boot-time join, or 60 s after a join made while it was on or had a device on it (so the page there can show the new address). `ap.mode` = always keeps it on. |
| fallback | A join hasn't worked within 30 s | Setup network on, the reason logged ("Wrong password", "Network not found", "No IP address from the router", …). The saved network is tried again every 120 s; not while a device is on the setup network, because a scan takes the radio off its channel. |

**Setup network** (decision D2): SSID `ap.ssid` (`RetroAmigaDrive`), WPA2-PSK `ap.pass` (`retroamigadrive`), channel `ap.channel` (6; it follows the home network's channel while both are up), at most 4 devices. Address 1.2.3.4/24, gateway 1.2.3.4, DHCP leases 1.2.3.10–1.2.3.60, DNS 1.2.3.4, DHCP option 114 (captive-portal URI) `http://1.2.3.4/`. 1.2.3.4 is a public address, harmless on an isolated network with no uplink.

**Captive DNS** (`main/net_dns.*`, packet builder `lib/WebUtil` `DnsReply.h`): while the setup network is up, a UDP server bound to 1.2.3.4:53 answers every A query with 1.2.3.4 (TTL 60). AAAA and other types get NOERROR with no answers; malformed packets are dropped. Only the first question of a query is answered.

**Station.** WPA2 or better when a password is set (an open network with the same name isn't joined), WPA3 and 802.11r (FT-PSK, common on mesh systems) supported, the strongest access point chosen. DHCP host name and mDNS name `wifi.host`. Power save is off (USB-powered; a responsive web page). The driver's own log is limited to warnings; the `wifi:` lines report every state change. **Passwords are never logged** (console echo masked: §8).

**mDNS** (`espressif/mdns`): `<wifi.host>.local`, service `_http._tcp` port 80 with TXT `path=/`, from the first connection; stopped in setup mode.

**Time.** SNTP (`pool.ntp.org`) from the first connection. `time.zone` (an IANA name, mapped to a POSIX rule) is applied with `setenv("TZ")`/`tzset()` at boot and on change. The clock counts as valid from year 2026. `net::setTimeFromClient()` sets it from a browser's clock only while it isn't valid (decision D14).

**IPv4 only:** `CONFIG_LWIP_IPV6=n`; the drive has no IPv6 address (`ping -6 amigadrive.local` fails).

**Allowlist** (`lib/IpAllowlist`, setting `net.allow`): ranges `a.b.c.d/n` (or one address); host bits are cleared on entry (`192.168.1.7/24` → `192.168.1.0/24`). Default: the RFC 1918 ranges `10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`. The setup network `1.2.3.0/24` and loopback are always allowed and aren't in the editable list, so an empty list means "only devices on the setup network". `wouldLockOut()` tells the UI when a change would shut out the browser making it. The web server enforces the list when a connection opens (§12).

**Console:** `wifi` (status), `wifi scan` (blocks about 2 s; networks de-duplicated by name, strongest first), `wifi scantest <s>` (scans back to back in a task of its own and prints a summary: the Wi-Fi load for USB test L1-W), `wifi join <ssid> [password]` (a name with spaces in "quotes"; the password is the rest of the line), `wifi forget`, `wifi ap on|off`, `net allow`, `net allow add|remove <range>`, `net allow reset` (the last resort if the web page is locked out), `ip`. `status` ends with the Wi-Fi line and the clock.

## 12. Web server
The admin page is served by the drive itself: ESP-IDF's `esp_http_server` on port 80, IPv4 only, started after Wi-Fi and listening on every interface (the setup network and the user's network). The API contract, with every endpoint and message, is [web-api.md](web-api.md).

**Threads** (all on core 1; the protocol task keeps core 0 to itself):

| Task | Priority | Does |
|---|---|---|
| `httpd` (the server) | 5, 8 KB stack | Accepts connections, runs the guards and ordinary handlers, and alone sends WebSocket frames |
| `web_w0` – `web_w2` (web workers) | 4, 12 KB each (internal RAM: they do flash I/O) | Requests flagged `ASYNC` (Wi-Fi scan and join, console lines, restart, saving disk changes, every library change, the disk list, a disk's files, the Trashcan, the storage routes: space, file lists and downloads, deleting, the SD card's format, eject, mount and speed test, queuing moves) and WebSocket console commands. Three, so a library edit still finds a worker while a scan and a save run. With all three busy, an `ASYNC` request gets `503 busy`. |
| `web_hub` | 2, 6 KB | Polls the state providers every 250 ms and forwards new log lines every 100 ms; keepalive |

Ordinary handlers must return quickly and never do file I/O; anything that may take long is `ASYNC`. Settings writes (NVS, a few ms) are fine in the server task. After every route (except `RAW_BODY` ones, which read their own) the dispatcher reads and drops a JSON body the handler left unread, for example because it refused the request first: httpd purges it for an ordinary handler but not for the copy an `ASYNC` route runs on, and the next request on the keep-alive connection would start with it (a `PUT /api/tags/<bad id>` showed it, 0.94).

**Guards.**
- **Allowlist:** `open_fn` checks the peer against `net.allow` (rebuilt on change) and closes a refused connection before any request is read. A non-IPv4 peer is closed too. Refused addresses are logged once a minute; esp_http_server's own per-connection messages are silenced (they would let any host on the network fill the log ring).
- **Host:** must name the drive: the station address, `1.2.3.4`, `<wifi.host>` or `<wifi.host>.local`. A wrong Host on a connection that arrived at 1.2.3.4 is redirected to `http://1.2.3.4/` (captive portal: covers `generate_204`, `hotspot-detect.html`, `connecttest.txt`, `ncsi.txt`); on the user's network it gets `421` (DNS rebinding).
- **State-changing requests** need `X-ARD: 1` (a non-CORS-safe header, so a cross-site page must preflight, and the drive refuses preflights) and an `Origin`, if present, that names the drive. JSON bodies: `application/json`, at most 16 KB.
- **WebSocket upgrade:** the Host and Origin rules, checked in the pre-handshake callback.
- **`web.devOrigin`** (advanced, empty by default) adds one accepted origin with CORS headers, for `tools/webdev.py`.

**Routing.** esp_http_server has one catch-all handler per method (and `/ws`); the drive matches its own route table (`web::on(method, pattern, fn, flags)`, patterns from `lib/WebUtil`: `*` one segment, `**` the rest), so the guards run once for every request and an unknown `/api/*` path gets a JSON 404. Other GET paths serve the web UI, with `index.html` for client-side routes.

**Web UI files** (decision D6/D7): `web/` is packed at build time by `tools/pack_web.py` (gzip level 9, mtime 0) into `build/web/web_assets.bin`, linked into the firmware, with a table (`web_assets.h`: path, MIME type, ETag = 16 hex digits of the SHA-256 of the gzip bytes, offset, length). Served gzip-encoded with the ETag and `Cache-Control: no-cache` (`no-store` for `index.html`); `If-None-Match` gets `304`. The UI always matches the firmware and works offline on the setup network. Before packing, `tools/check_web.py` fails the build if a control in `web/` has no tooltip (§13).

**WebSocket hub** (`/ws`, at most 4 clients; a fifth is closed with code 1013).
- **State providers:** `state::provide(name, fn, periodMs, watchedMs)`. Each is serialised on its period and compared with the last copy; only changed providers are sent. A provider with a `watchedMs` (a live meter: `touch`, `leds`, 100 ms) also runs at that rate for the clients that ask with `{"t":"watch","names":[…]}`, and only they get those frames. A new feature gets live data on the page by registering a provider. Now: `drive`, `tracks` (1 s), `net`, `sys` (2 s), `rev`, `library` (`rev` and counts, from cached atomics: pages refetch their lists when `rev` moves), `sd` (the card's state, 500 ms), `storage` (changes waiting for a card, move jobs; 500 ms), `touch` and `leds` (§18; 1 s, 100 ms watched). `drive.volume` is the inserted disk's volume name, read from its root block in the RAM copy (one 512-byte copy under the media lock per check, no file I/O).
- **Log:** the hub reads the log ring itself from a cursor (no second queue), in frames under 8 KB. A client more than 64 KB behind skips lines and is told (`gap`).
- **Sending:** each client has a queue; one server job (`httpd_queue_work`) sends whatever is waiting, so the server's small control queue never fills. A send that fails, or blocks for 2 s, drops the client. The server pings every 20 s and closes a client silent for 60 s.
- **Console:** `cmd` runs in a web worker through `console::run` with output capped at 16 KB; the line (passwords masked) goes into the log ring with source `web`.

**Memory.** Internal RAM is the scarce resource with Wi-Fi, lwIP and the server running: `malloc` of more than 4 KB goes to PSRAM (`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096`; IDF's default 16 KB let a 9 KB settings response take the internal free minimum down to 16 KB). **JSON documents live in PSRAM** (0.82): ArduinoJson allocates each string and slot pool on its own, all under 4 KB, so with `malloc` a settings response took ~33 KB of internal RAM for a moment. Every document is a `JsonDoc` (`lib/JsonAlloc`), whose allocator `main.cpp` sets first thing to one that prefers PSRAM (`heap_caps_malloc_prefer`, internal RAM if PSRAM is full); the native tests keep `malloc`. With the SD driver holding ~7 KB, free internal RAM after boot is ~45 KB, the minimum after a settings request ~30 KB (11 KB on 0.81) and after the web checks W1–W29 ~18 KB (10 KB on 0.81), now set by an SD move's 6 KB task stack and the driver's 8 KB DMA bounce. Code that needs internal or DMA memory asks for it with `heap_caps_malloc`.

**Console:** `web` shows the request, refusal and busy counters, the busy workers and WebSocket clients.

**Tools:** `tools/webdev.py` serves `web/` from disk (`--drive <ip>` proxies the API, `--mock` answers from `tools/webdev_fixtures/`); `tools/webtest.py` checks the board (TEST_PLAN W1–W29).

## 13. Web UI
The admin page (`firmware/web/`): plain ES modules, custom elements and modern CSS, with no framework, no build toolchain and nothing from the internet (the setup network has none). How to extend it, the theme tokens and the components: [WEB_UI.md](WEB_UI.md).

- **Shell** (`app.js`): the screen title bar with live status chips (DF0 with a floppy lit like the drive's LED, red only while writing, and the disk's title, whose tip lists the loaded collection's disks in order with `>` at the one in the drive; a USB icon: a plug while a computer is connected, a computer while an emulator uses the drive, none without one; SD; RFID; Wi-Fi signal; a crossed-out power symbol while disk changes are unsaved; the `?` help toggle), the drawer menu built from `GET /api/ui` (a bottom bar with "More" on narrow screens), and one Workbench window per page. Pages are ES modules, imported the first time they're shown; the firmware decides which exist (`webui::addPage`, with an optional capability), so a feature's page appears only with the feature.
- **Live data** (`core/ws.js`, `core/store.js`): the WebSocket's state providers go into a store that pages watch by path (`drive.led`). While the WebSocket is down the page polls `GET /api/state`. The drive sends `sys` every 2 s, so 2 s of silence gets a ping, 3 s shows the **Guru Meditation** band, and 4.5 s drops the socket and reconnects: a restarting drive never closes its sockets. When contact returns after the band, the page reloads itself (the restart is often a firmware update, with a new web UI); a `hello` from different firmware reloads it too. The router lets reloads through rather than turning them into in-page navigations.
- **Tips:** every control has a plain-language tip (`tip=`/`data-tip=`), shown after 400 ms hover, on keyboard focus, after a 500 ms long press, or on a tap in help mode. `tools/check_web.py` enforces this at build time; `webui::addPage` asserts a tip, and the settings registry refuses a setting or group without one (checked at boot, §8).
- **Settings** are drawn from the schema (`<ard-settings-form>`): a new setting appears in its group with no front-end work. Each change is saved on its own (switches, sliders and cycle gadgets 500 ms after the last change; text, password and list fields on Enter or leaving the field). A save check can veto a change: the Network access tab warns before an allowlist change would lock this browser out.
- **Look:** Workbench 1.3 (default), Workbench 3.1 and high-contrast themes, and the Topaz Unicode font (ISC; or the system font), chosen per browser under Settings > Appearance. Icons are 16 × 16 pixel art drawn with the theme's pens (`tools/icons.txt` → `tools/make_icons.py` → `img/icons.svg`).
- **Pages now:**
  - **DF0:** (`pages/drive.js`, the default page): a drawing of the drive whose slot and LED follow `drive`; the collection, disk k of N, volume, DD/HD, write protection and path; the eject-gap countdown or "Loading…"; Next disk, Choose disk, Eject, Insert… (the library's collections, searchable by name or title; one with a disk in the Trashcan is greyed, its tip saying why) and Save now (while changes are unsaved). A quick insert shows as "Quick insert: <disk>". Activity: "Emulator connected" / "No emulator" / "USB not connected" with DTR and bus; motor, cylinder, head and selected unit; a head-position bar; an 80 × 2 track map, green for reads and red for writes, fading over a minute, each cell's tip saying when. The disk's files (`/api/drive/dir`, refetched on a disk change and once changes are saved) with a free-space gauge, and the drive's counters.
  - **Console** (`pages/console.js`): the log (history from `GET /api/log`, then the WebSocket; polling while it's down), up to 5000 lines in the browser, drawn virtually; source, level and text filters; pause (also by scrolling up), clear, download; the `log.trace` level. A command line (`1>`) with history (↑/↓, `localStorage`) and Tab completion, output shown under the command; buttons for the `WEB` commands; a searchable list of every command.
  - **Settings:** every group as a tab, plus Appearance (theme, font, help mode on touch screens). Panels above some groups: Wi-Fi (status, scan, join with a result that says where the drive is now, forget), Network access (this browser's address, an allowlist editor that names each range and shows the effect before saving, a lockout warning, restore defaults), Sound, Drive (the FloppyBridge warning under 1000 ms), Time (the drive's clock), Touch logo and Lights (§18).
  - **Library** (`pages/library.js`, order 20): every disk, fetched once and searched and filtered in the page (every word in the name, title, file name, volume, keywords, publisher, catalogue title or a collection's name; where it is, DD/HD, not in a collection, missing, write-protected), refetched when `library.rev` moves; a sortable list or Workbench-style icons; a toolbar for a selection (add to a collection, make a collection, move to the SD card / drive memory, write-protect or not, download, delete). Adding disks: drop files or folders anywhere on the window (an overlay shows), **Add disks…**, **Add a folder…**; `.adz`/`.adf.gz` (`DecompressionStream`) and `.zip` (`core/zip.js`: the central directory, stored and deflated entries) unpacked in the page; the upload list (`core/uploads.js`): per file the size, volume, status, progress with speed and time left, the catalogue's answer or a choice, Cancel, Retry, Add anyway, What's this?, Open; then the "Make collections?" requester. **New blank disk…**, **Rescan storage** (progress, then the files found to Import and the missing disks to remove). The detail panel (full screen on a phone): name, title, publisher and year (the catalogue's shown greyed when empty), keywords, notes, write protection, the catalogue title (Change…, Not this, or the candidates of a pack), artwork from the catalogue when the browser has internet (a logo, else fanart, else a box; Europe, UK, World first; hidden if it doesn't load), the Wikipedia link, the file and Move, its collections, the files on the disk, Insert now (with a collection it's in, or on its own), Download, Delete. The page asks before closing while uploads are going.
  - **Collections** (`pages/collections.js`, order 30): the collections in order, dragged or moved with arrow buttons (the first goes in at power-up), searchable; an editor: name (checked as you type), title with catalogue autocomplete (`<ard-autocomplete>`: the folded query, 150 ms debounce; choosing a title links the collection and proposes a name), notes, the disks in order (drag, arrows, remove, Add disks… from the library, at most 10, "Fill from the library" with the title's other disks and the missing ones named), cover, Save, Insert… (at a chosen disk), Duplicate, Delete.
  - **RFID Tags** (`pages/rfid.js`, order 40; always listed, so a missing reader shows its wiring help): the reader's state light (Ready, Not responding, Turned off) and chip; a card for the tag on the reader (its UID and kind, and the collection and disk it puts in, or "Not linked yet"), which jumps when a tag arrives; **Link a new tag** (a wizard: put the floppy on the drive, the page carries on by itself; a linked tag asks "Change it?"; choose the collection (searchable; **New collection…** opens the Collections editor and comes back once it's made), the disk and a nickname filled in from them; Done); the linked tags in a table (nickname, ID, collection, disk, last seen) with **Change…** and **Forget**. An unknown tag on any other page raises a toast with **Link it…**, which opens the wizard for it. The Collections editor lists a collection's tags and has **Link a tag…** (the wizard with the collection chosen). The screen bar's RFID chip appears once a reader has answered: ready, the collection on the reader, a new tag, no reader, off.
  - **Trashcan** (`pages/trash.js`): the disks and collections in the Trashcan (name, when deleted, details), the space they take; **Put back** the selection (or double-click a row), **Empty Trashcan** (a danger requester with the count and the space). Refetched when `library.rev` moves.
  - **Storage** (`pages/storage.js`, order 60): two volume panels, "Drive memory" and "SD card", each with a gauge (the card's type, name, size, file system, speed and folder; or why there's no usable card: none, safely removed, not FAT32); **Safely remove card**, **Use the card again**, **Format card** (a danger requester you type FORMAT into), **Speed test**; where new files go (cycle gadgets bound to `storage.images` / `storage.labels`, and where images go now); **Move all to the SD card / to drive memory** with a progress bar from the `job` messages and Stop; a banner for each change waiting for a card that was taken out (Save to drive memory, Discard changes); a file browser per volume (folders, size, date, an "In library" / "In the Trashcan" / "Not in library" badge; Download, Delete for files not in the library); the Trashcan's size with a link.
  - **About:** version, health (memory and PSRAM with their lowest, uptime, temperature, Wi-Fi with signal and channel, the clock and where it came from), licences, **Restart** and **Run setup again**.
- **First-time setup** (`core/wizard.js`): offered to a browser on the setup network while no Wi-Fi network is saved and `ui.wizardDone` is off. Welcome, join your Wi-Fi (scan, password), done (the new address, and how the BOOT button changes disks). "Skip setup" is always there; finishing or skipping sets `ui.wizardDone`.

## 14. SD card
A microSD card holds disk images (and, later, label art) when the user chooses (§6). Settings and the library stay internal.

**Hardware** (§10): a 3.3 V SPI microSD module with no card-detect pin, on SPI2_HOST's IO_MUX pins: CS 10, MOSI 11, SCK 12, MISO 13 (pulled up). The module is SPI-only. Test card: SL16G, 16 GB SDHC, FAT32.

**Driver** (`main/sdcard.*`):
- `spi_bus_initialize(SPI2_HOST, max_transfer_sz 4096, SPI_DMA_CH_AUTO)` once at boot; `esp_vfs_fat_sdspi_mount("/sd", format_if_mount_failed=false, max_files=8, allocation_unit_size=32 KB)`.
- **Clock (`sd.mhz`, default 40):** the card agrees to 20 MHz over SPI (it doesn't enter high-speed mode), so for 40 the driver mounts at 20 and then sets the clock to 40 MHz with `sdspi_host_set_card_clk` (outside the SD specification; `sd test` passes at it on this module and card: TEST_PLAN SD1). 10 is for marginal wiring. A change applies at once.
- **Data buffers:** the SD driver moves data by DMA from internal RAM only. Transfers into PSRAM (the image copies, FATFS's caches) go through a temporary DMA buffer of up to 8 KB that the driver allocates per transfer (halving it when RAM is short), so idle the card holds about 1.6 KB of internal RAM; the bus and driver about 5.6 KB more.
- **Mounting at boot** happens before the library loads, so a collection on the card can go in at power-up.
- **Presence (no card-detect pin):** the `sd` task (core 1, priority 1, its 6 KB stack in PSRAM: it never writes flash) owns mounting. While mounted, it sends CMD13 (`sdmmc_get_status`) every 2 s, but only while no other task is using the card; two failures in a row mean the card was taken out (`lib/StoragePaths` `Presence`). While unmounted, it tries to mount every 3 s, quietly: only state changes are logged (the SD and GPIO drivers' own messages are silenced). After **Safely remove** it doesn't remount the card until it has been taken out (a card init every 3 s tells), or until **Use the card again**.
- **`sdcard::Busy`:** every file operation on `/sd` holds one for its whole length (open to close). It refuses (and the operation says "The SD card isn't in.") while the card is out or being unmounted. The status poll runs only when none is held, and an unmount waits up to 10 s for them to end.
- **Unmounting** tells the listeners first (`sdcard::onEvent`: media, the library, the web toasts): on a deliberate unmount (Safely remove, format) they may still save to the card; when it was taken out, file operations already fail.
- **State** (`sdcard::info()`, the `sd` provider, `GET /api/storage`): present, mounted, ejected, type (SDSC/SDHC/SDXC), product name, file system (FAT32/FAT16/FAT12), sizes and free space (read with `f_getfree` after mounting and after writes, in the sd task), clock (and whether forced), a plain-language error for a card that answers but can't be used ("This card uses exFAT…", from its boot sector; IDF 6.1's FatFs has no exFAT: `FF_FS_EXFAT` is 0), the card id (CID serial + capacity: tells whether the same card came back).
- **Folders:** `sd.root` (default `/amiga`) with `images/`, `labels/`, `trash/` and `backups/`, made on every mount.
- **Format** (FAT32, 32 KB clusters; `esp_vfs_fat_sdcard_format_cfg`, or a forced mount-and-format for a card that can't be mounted): refused while a disk from the card is in the drive, while changes wait for a card, or while images are being moved.
- **`sd test [MB]`** writes a pseudo-random file in 32 KB blocks, fsyncs, reads it back comparing each block's CRC32, and deletes it, in the sd task (the console returns at once; the result goes to the log). The Storage page's speed test does the same with 4 MB.

**Images on the card** (§6, `main/media.*`): the storage task loads and saves them as internal ones, under `sdcard::Busy`, but keeps the inserted image's file open from its first save until the eject (or `media::flushNow`, or the card going), writes the changed span rounded out to whole tracks (11 × 512 bytes on DD, 22 × 512 on HD) and fsyncs once per save. New and moved images are written at their full size in one pass, so FAT allocates their clusters together; saves never extend a file. Loading from a card that isn't there fails at once with "The SD card isn't in." (`insert` checks first), and the disk shows as missing.

**Taking the card out while a disk from it is in the drive:**
- The disk leaves the drive (no disk; Disk Change latches).
- If the Amiga's changes to it weren't saved yet, the RAM copy is kept as an **orphan** (path, card id, changed span), with the LED dim red, `status`, a toast and the Storage page saying: "The SD card was removed before the Amiga's changes to 'X' were saved. Put the same card back to save them." A save that was under way when the card went joins the orphan.
- **The same card back** (same card id): the orphan is saved to its file and freed, with a toast.
- **Another card:** the orphan stays. The Storage page offers **Save to drive memory** (`/images/<name>-recovered.adf`, a new disk in the library) or **Discard changes**.
- Orphans live in RAM only: **they are lost at power-off.** A restart from the web page is refused while one exists.
- With no disk from the card in the drive, taking it out only changes the state (and the library's missing flags).
- `sd simulate remove|back|other|off` exercises all of this without touching the card.

## 15. Catalogue
The **catalogue** is a read-only list of Amiga software: 38,846 **titles** of every type (games, applications, demos, educational, cover disks, system disks, others) with name, year, publisher, type, artwork file names and a link, plus the CRC32 of 50,843 known disk images. It lets the drive **recognise a disk file** by its CRC32 alone (title, "disk 2 of 4") and **suggest titles** as the user types. The user's own disks and collections are the **library** (§3); the library refers to catalogue titles by ID only.

**Source data:** `catalogue/amiga_min.json` (7.5 MB, Git LFS; titles from the LaunchBox Games Database, disk CRC32s from the TOSEC 2025-03-13 pack; `catalogue/README.md`). It never goes onto the drive: `tools/build_amigadb.py` (Python standard library only) validates every field and builds `build/amigadb.bin` (4,739,268 bytes), which is flashed into its own partition. Its tests are `tools/test_build_amigadb.py`.
- **Validation** stops with the record's ID on anything unknown: fields, types, `Type` 0–6, `Disk` 1–24, `Of` 1–20, CRCs of 8 lower-case hex digits, years of 4 digits, the region codes below, image file names `^(r2_)?<lower-case uuid>\.(png|jpg)$`, unique IDs and names, at most 255 disks or images per title. The real file must give the known counts (records, disk entries, distinct CRCs, CRCs on more than one title, titles with disks, images, titles with images, links, publishers, longest name), or the build fails and writes nothing; so does a file larger than the partition.
- **Deterministic:** sorted sections, no dict-order dependence, and a fixed build date (the JSON file's git commit time, else `--date`, else 0). Python 3.13 (Unicode 15.1) and the IDF's 3.15 (Unicode 17.0) give byte-identical files, so the build runs the IDF's Python. `--verify <bin>` parses a file back with an independent reader and compares every field with the JSON.
- **Record order:** the original LaunchBox titles first, in the JSON's order (its leading run of numeric IDs), then the rest sorted by search key, then name, then ID.

**File format** (`amigadb.bin`, version 1). Little-endian; every section starts on a 4-byte boundary; strings are UTF-8 and NUL-terminated; every offset is from the start of the file. Readers copy multi-byte fields out with `memcpy` (no casts of pointers into the file).

Header (64 bytes):

| Offset | Type | Field |
|---|---|---|
| 0 | char[4] | magic `AMDB` |
| 4 | u16 | format version (1) |
| 6 | u16 | flags (0) |
| 8 | u32 | total file size |
| 12 | u32 | CRC32 of everything after the header |
| 16 | u32 | record count |
| 20 | u32 | disk-entry count |
| 24 | u32 | image count |
| 28 | u32 | publisher count |
| 32 | u32 | build date (Unix seconds; 0 = not set) |
| 36 | u32 | section count N |
| 40 | 24 bytes | reserved (zero) |

Then N section-table entries `{u32 id, u32 offset, u32 length}`, then the sections in id order:

| Id | Name | Contents |
|---|---|---|
| 1 | `RECORDS` | 20 bytes per title: `u32 name_off, u32 key_off, u16 pub_idx (0xFFFF none), u16 year (0 unknown), u8 type, u8 disc_count, u16 reserved, u32 disc_start` |
| 2 | `NAMES` | display names |
| 3 | `KEYS` | search keys, one per title, in record order |
| 4 | `PUBLISHERS` | `u32 offsets[pub_count + 1]` (the last is the end), then the strings, sorted by bytes |
| 5 | `DISKS` | 8 bytes each: `u32 crc, u16 record, u8 disk, u8 of (0 unknown)`; grouped by title from `disc_start`, by disk then CRC within one |
| 6 | `CRC_INDEX` | 8 bytes each: `u32 crc, u32 disks_index`, sorted by CRC then index |
| 7 | `NAME_INDEX` | `u16 record` per title, sorted by key (bytes), then record |
| 8 | `IDS` | `u32 id_off` per title, then the ID strings |
| 9 | `ID_INDEX` | `u16 record` per title, sorted by ID (bytes) |
| 10 | `IMAGES_IDX` | 8 bytes per title with images: `u16 record, u8 count, u8 pad, u32 image_start`, sorted by record |
| 11 | `IMAGES` | 20 bytes each: `u8 uuid[16], u8 flags, u8 pad[3]`; by kind (Logo, Disc, Fanart, Screenshot), then the JSON's order |
| 12 | `URLS` | 8 bytes per link: `u16 record, u8 flags, u8 pad, u32 str_off`, sorted by record, then the strings. Flag bit 0: the `https://en.wikipedia.org/wiki/` prefix was removed |

- **Image flags:** bits 0–1 kind (0 Logo, 1 Disc, 2 Fanart, 3 Screenshot); bit 2 an `r2_` prefix; bit 3 `.jpg` (else `.png`); bits 4–7 the region: 0 none, 1 EU Europe, 2 WW World, 3 NA North America, 4 UK United Kingdom, 5 DE Germany, 6 FR France, 7 US United States, 8 ES Spain, 9 IT Italy, 10 AU Australia, 11 SE Sweden, 12 OC Oceania, 13 FI Finland, 14 NO Norway, 15 BR Brazil. An image's address is `https://images.launchbox-app.com/` + its file name (`amigadb::IMAGE_BASE_URL`, the only copy).
- **Search key:** the name in Unicode NFKD, combining marks dropped, lower-cased, every run of characters outside `a-z0-9` replaced by one space, trimmed ("Svar På Tal" → `svar pa tal`). The browser applies the same rule to a query (`catalogue/fold-vectors.json` holds every non-ASCII name and 50 others with their keys, to check it against). The drive does no Unicode work: it folds a query with an ASCII-only rule (A–Z lower-cased, every run of anything else, bytes ≥ 0x80 included, → one space), which leaves a folded query unchanged.
- **IDs** are strings: numeric for LaunchBox titles, slugs for the rest, and a slug can be all digits ("1941"), so the origin is never inferred from an ID.

**Partition** `amigadb` (data, subtype 0x40, so nothing mistakes it for a file system): **0x490000 at 0xB60000**, just below the core dump, so LittleFS kept its offset. Its size is the file rounded up to 64 KB (the MMU page) with **no spare room**, by the user's choice: the data is frozen. A larger catalogue needs a new partition table, flashed over USB (OTA can't change it), and that erases LittleFS. `idf.py build` builds the file (only when the JSON or the converter changed); **`idf.py -p COMx amigadb-flash`** writes it (about 3.5 minutes; not part of `idf.py flash`).

**Reader** (`lib/AmigaDb`, plain C++17, no ESP-IDF, no heap, no state after `open`): works on a `(pointer, length)` view, the mapped partition on the drive and a file in memory in the host tests (`test/test_amigadb`, which needs `build/amigadb.bin`). `open` checks the header and section table (bounds, alignment, counts against lengths, string sections ending in NUL), so a damaged file gives a `Status` (too small, bad magic, unsupported version, wrong size, bad section table, bad CRC) and never a read outside the view.
- **CRC lookup:** binary search over `CRC_INDEX` for the first entry, then every adjacent match: a pack disk returns all its titles.
- **Search**, best first, no duplicates, at most 50: (1) names starting with the query (binary search over `NAME_INDEX`, then forward); (2) a word starting with it; (3) the query anywhere. Tiers 2 and 3 come from one pass over `KEYS` (about 740 KB), keeping the best by key; within each tier, results are sorted by key. A one-character query matches name starts only; an empty one nothing. The pass is the hot loop: one byte loop per key, compiled `-O2` even in a debug build. A worst-case 3-letter search takes about 50 ms (60 ms with the web UI under load; TEST_PLAN C6).
- `ARD_CATALOGUE_KEYS_PSRAM` (Kconfig, off) would copy `KEYS` into PSRAM: measured, it saves only about 4 ms per search (flash and PSRAM share the cache and the scan is mostly CPU), so it stays off and costs no RAM. `catalogue bench` measures both.

**On the drive** (`main/catalogue.*`):
- **Mapped only for each use**, never kept mapped: code runs from PSRAM so that flash writes don't stall USB (§6), and a lasting mapping would undo that. Each call maps the partition with `ESP_PARTITION_MMAP_BLOCKS_WRITE` under one mutex, opens the header (under 0.2 ms), does its work, **copies the results out** and unmaps. Inside a mapping nothing writes flash, takes another lock or waits, so a flash write waits at most one search (about 50 ms) and nothing can deadlock (a writer waiting for the mapping never holds what the mapping's owner needs). Callers (the console, the API, the library) only ever get copies. The mapping takes 73 MMU pages, with PSRAM mapped too.
- **At boot** (before media, so the library's checks can use it): the header is read with `esp_partition_read`; an erased partition is "not flashed", a wrong magic "bad header", another version "unsupported version N". Without it the catalogue is off and everything else works; the API answers 503 and the About page says "not installed". Internal RAM used: under 5 KB.
- **CRC check:** a low-priority core-1 task reads the whole file in 64 KB mapped pieces with a tick between them (about 0.6 s); a bad CRC turns the catalogue off with a log line. `catalogue verify` runs it again. USB latency is unaffected (TEST_PLAN C7).
- **Console** `catalogue [search <text> [limit]|lookup <crc>|entry <id>|verify|selftest|bench [seconds]]`; state provider `catalogue` `{present, version, records, crcOk}`; UI capability `catalogue`; API `docs/web-api.md` §10.
- **Library link** (§3): disks get `catalogue {id, disk, of}` automatically when their CRC32 matches exactly one title (or the user's choice when they are added, §3 "Adding disks"); collections get `catalogueId` from the user (the Collections editor). `GET /api/disks/{id}` and `GET /api/collections/{id}` resolve them to the title; `GET /api/disks` adds the title's name to each link (looked up once per ID and kept), so lists can show and search it.

**Attribution:** "Software catalogue: LaunchBox Games Database. Disk checksums: TOSEC." on the About page, with links.

## 16. RFID
Each printed floppy carries an RFID tag; putting it on the drive puts its collection in, and taking it away ejects. **Only a tag's UID is read; nothing is ever written to a tag**, so any ISO 14443-A tag works: NTAG213/215 stickers (7-byte UIDs), MIFARE Classic cards and fobs (4 bytes), 10-byte UIDs. The user hasn't chosen the tags for the printed floppies yet; the bench tests use two MIFARE Classic 1K cards.

**Hardware:** an RC522 module (NXP MFRC522, **3.3 V only**; the bench reader is a genuine v2.0, VersionReg 0x92) on SPI3 at 4 MHz (§10). The board is an RC522 MINI (MH-ET LIVE). It sits on a tray under the mechanism module's base, with its antenna centred under the tag of a loaded disk, about 12 mm away (`hardware/drive/drive_module_v2/`). The read distance through the module is still to be measured with real tags (TEST_PLAN R2).

**Driver** (`lib/Rc522`, plain C++ behind `SpiBus`, `ResetPin` and `Clock`; written from the MFRC522 datasheet and ISO/IEC 14443-3, with the Arduino MFRC522 library (Unlicense) read for behaviour):
- `init()`: a hard reset on RST (50 ms for the oscillator), then 106 kBd without hardware CRC, the timer (TAuto, prescaler 0xA9: 25 µs ticks, reload 1000 = **25 ms** answer timeout), 100 % ASK, CRC preset 0x6363, `ValuesAfterColl` = 0, the receiver gain (`rfid.gain`) and the antenna on. VersionReg 0x00 or 0xFF means no reader.
- `transceive()`: FIFO, `BitFramingReg` (7-bit short frames), StartSend, then `ComIrqReg` polled with a 1 ms sleep between reads (the task yields; a poll with no tag takes the chip's 25 ms, with a 40 ms safety stop). Parity, protocol and overflow errors are errors; a collision is reported as such.
- `readUid()`: **WUPA** (so a tag that stays on the reader answers every poll, although it was halted), anticollision and SELECT through cascade levels 1–3 (the cascade tag 0x88 dropped, each level's BCC checked, SELECT's **CRC_A computed in software** and the SAK's checked), then **HLTA**. Collisions are reported, not resolved: one printed floppy carries one tag, and two floppies on the reader is the user's to sort out.
- The tag's kind (MIFARE Classic 1K/4K, NTAG / Ultralight, …) comes from its SAK and UID length; it's only shown.

**Polling** (`main/rfid.cpp`): a task on core 1 (priority 2, 4 KB stack) polls every **150 ms**. It never touches USB or the media lock.
- A UID goes to `lib/RfidTracker`: a tag **arrives** after 2 reads (no other tag in between, no gap longer than `removeMs`) and **leaves** once it hasn't been read for `rfid.removeMs` (1.5 s: polls miss a tag now and then). A different tag replacing it gives Left, then Arrived. A collision or a garbled answer is "unsure": the present tag is still taken to be there.
- **Reader health:** VersionReg and the init settings are checked every 10 polls; a reader that lost its settings (a power glitch) is set up again. After 5 failed polls in a row (commands that never finish, or a bad VersionReg) the reader is "not responding": the tag on it is forgotten **without** a Left (a lost reader isn't a tag taken away, so the disk stays in), and init is retried every 5 s. The same happens when `rfid.enabled` is turned off (antenna off, RST low).
- The events go to the main loop, which acts on them (never the USB task).

**What tags do** (`rfid::service()`, main loop):
- **A known tag arrives** (the library's `tag` records, §3): if its collection is in the drive at that disk (or going in), nothing changes; otherwise its collection goes in at that disk through the eject gap (`rfid.onArrive` = insert), with a toast "Lemmings (disk 1) inserted from its tag." The tag then **owns** that collection in the drive. `lastSeen` is saved at most once an hour per tag (journal wear). A tag whose collection is in the Trashcan raises an error toast instead.
- **An unknown tag arrives:** a WebSocket `rfid` message `{event: "arrived", uid, unknown: uid}`; the web page offers to link it. Nothing else happens.
- **The tag leaves:** with `rfid.onLeave` = eject, the drive ejects, **but only if the collection in the drive is the one this tag owns**: a disk put in from the web, the console or another tag stays. The BOOT button still changes disks within the collection, and taking the tag away still ejects it.
- Every arrival and departure posts `TAG IN` / `TAG OUT` (§7), so a future sound driver can play insert and eject sounds, and sends an `rfid` WebSocket message.

**Settings** (group `rfid`, "RFID tags"): `rfid.enabled` (on), `rfid.onArrive` (insert / nothing), `rfid.onLeave` (eject / keep), `rfid.removeMs` (500–5000 ms, 1500; advanced), `rfid.gain` (18, 23, 33, 38, 43 or 48 dB, 48; advanced: lower it if tags are read from too far away).

**Tags in the library:** `{uid, coll, disk, nickname, lastSeen}`, keyed by the UID in upper-case hex. `putTag` checks the UID (4, 7 or 10 bytes), that the collection exists and isn't in the Trashcan, 1 ≤ disk ≤ its disk count, and a nickname of at most 40 characters. When a collection loses disks (an edit, or a disk deleted for good), its tags pointing past the end move to its last disk, with a log line. Deleting a collection for good deletes its tags.

**Simulation:** `rfid sim <uid>` (console) or `POST /api/rfid/sim {uid}` puts a simulated tag on the reader until `rfid sim off` / `{uid: null}`: the task feeds the tracker with it instead of the reader's reads, so everything above can be tested without hardware (also with no reader at all). The state shows `sim`.

**State provider `rfid`** (also `GET /api/rfid`): `{enabled, reader: {found, ok, state, version, chip, errors, collisions}, present: {uid, bytes, atqa, sak, kind, sim, mapped: {coll, collName, disk, of, nickname, trashed} | null} | null, sim}`. UI capability `rfid` = a reader answers (the screen bar's chip); the RFID Tags page is always listed. API: [web-api.md](web-api.md) "RFID".

## 17. Labels

Each **collection** has one label: it goes on the printed floppy that carries the collection's RFID tag (§16), so it stands for all its disks; labels are never made per disk. The label is an **Avery L7164** (63.5 × 72 mm), stuck on the front of the floppy below the shutter and wrapped over its bottom edge onto the back: one picture becomes the front panel (the top 74.9 %), the spine (74.9–79.6 %, flat only between 647 and 667 of 850 rows) and the back flap, drawn upside down below the first fold. There are three ways to get one: **make it with OpenAI on the drive**, **copy the prompt** into any AI and upload what it draws, or **upload any picture** and crop it (or copy one onto the SD card on a PC). No Claude API (the user's decision).

**Files** (`main/label_store.*`): JPEG (the user's decision: opens everywhere, ~5× smaller than PNG at this size, no visible difference in print; a PNG or WebP copied in on a PC is used as it is). The drive never re-encodes a picture (it can't): thumbnails are made by the web page.
```
<labels dir>/<folder>/<folder>-label.jpg      the label: 1500 × 1700 (the crop tool) or 1504 × 1696 (OpenAI)
<labels dir>/<folder>/<folder>-thumb.jpg      its thumbnail, 188 × 213, made by the page
<labels dir>/<folder>/<folder>-label.new.jpg  a generated candidate, until accepted or discarded
```
- `<folder>` is the collection's folder name, the same as its images folder (`Library::folders()`, §3 "Where files live"); `<labels dir>` is `/labels` in the drive's memory or `sd:<sd.root>/labels` on the card. A new label goes where `storage.labels` says (auto: the card when it's in); a replaced one stays on its label's volume. Labels move between the volumes with the storage jobs (`POST /api/storage/move-all {kind: "labels"}`: copied, read back, then the original deleted).
- **At most 6 MB** a picture (a JPEG label is ~0.7–1 MB), 512 KB a thumbnail; written in one pass (`.part`, `fsync`, rename; on FAT the old file goes first: it can't rename over one). Saving a label deletes the old thumbnail; the page draws a new one when it next shows the collection and `PUT`s it.
- **Placement:** in its spare time the storage task (`labels::idleStep`, after the library's own work) moves a label whose collection was renamed (or restored as "(restored)") to `<new>/<new>-label.<ext>`, with its thumbnail and candidate, and removes the empty folder. It only tries the labels lock, so it never waits for a picture being written.
- **Copied in on a PC:** the scan that imports images (power-up, card mount, Rescan) also looks in `labels/<folder>/` of each collection without a label. The first picture there (`.jpg`, `.jpeg`, `.png` or `.webp`; `-thumb`, `.new.`, `.part` and `._` files aside) becomes its label, renamed `<folder>-label.<ext>`, with a toast. Folders of pictures no collection has are logged and listed (`GET /api/labels/status` `unmatched`), not imported.
- A collection in the Trashcan keeps its label where it is; deleting it for good deletes the label, thumbnail and candidate and the empty folder (`libstore::purge`, which refuses while the card holding them is out).
- The labels lock covers every change to a label's files for its whole length; lock order labels, then the library. The candidate's path is kept in RAM (a candidate left by a restart is overwritten by the next one).
- **ETag:** `<CRC32 of the label's path and the collection's updated time>-<a number new every boot>-<changes since boot>`: no file I/O, so `GET /api/collections` lists it, and thumbnails are cached until they change.

**The prompt** (`lib/LabelPrompt`, plain C++): the brief (setting `labels.brief`, Text; its default is `main/label_prompt_default.txt`, the user's brief from `plan/reference/label-prompt-template.md` **verbatim**, embedded) with its line starting `[Describe the label here` replaced by the content section. The content section is the template `labels.content` (default below) with its placeholders filled; a line made only of empty optional parts is left out.
```
Title: {title}
{disks_part}{publisher_part}{year_part}
Base the artwork on the original Amiga release of {title}: use its original box art, logo and any characters,
and the publisher's original artwork style and colours from the Amiga era. Do not invent a different logo.
{references_part}
TEXT TO PRINT (spell exactly):
- Front panel: "{title}" as the logo or title{front_extra}.
- Spine: "{spine}" (one short line, upside down as described above).
- Back flap: "{back}" (upside down as described above).

STYLE NOTES: {style}
```
- `disks_part` "The original came on N disks." and `front_extra` (", and "N disks" small in a bottom corner of the front panel") only when the collection has more than one disk; `publisher_part` "Publisher: …", `year_part` "Year: …"; `spine` the title cut to 32 characters; `back` "Publisher · Year" (either alone), else the collection's name; `style` the setting `labels.style`.
- **Fields:** the collection's title (else the catalogue title's name, else the collection's name), `of` = its number of disks, publisher and year when all its disks agree. The catalogue (§15) fills what's left empty, from the collection's `catalogueId` or, without one, the title every disk is linked to; the user's own fields always win.
- **Reference artwork:** at most 4 of the catalogue title's images, one per kind in the order Logo, Fanart, Disc, Screenshot, preferring region EU, UK, WW, NA, then any. `references_part` says "The attached reference images are the original Amiga artwork of {title} (logo, cover art, disk label, screenshot). Match their logo, characters, style and colours." for generation (with `labels.refs` on), and "The reference images linked below are …" followed by one URL per line for copy-the-prompt (always, when there are some). The LaunchBox terms allow this use (§15).

**OpenAI** (`main/label_gen.*`; the API as documented on 29 Nov 2026):
- **With reference images:** `POST <labels.endpoint>/edits`, JSON with `images: [{"image_url": "<LaunchBox URL>"}, …]`. **OpenAI fetches the pictures itself; the drive never downloads them.** Without: `POST <labels.endpoint>/generations`. Both with `model` (`labels.model`, default **`gpt-image-2.5-flare`**: the docs list custom sizes for the 2.5 models, not yet for 2.6), `prompt`, `size` **1504x1696** (multiples of 16, ratio 0.887 against the label's 0.882, above the 655,360-pixel minimum), `quality` (`labels.quality`, high), `output_format` jpeg, `output_compression` 92, `background` opaque, `n` 1. The answer carries the picture in base64 in `data[0].b64_json`. `labels.endpoint` defaults to `https://api.openai.com/v1/images`; another (e.g. `tools/fake_openai.py`, plain HTTP) logs a warning.
- **One job at a time**, in a task on core 1 (priority 2, made on the first job and kept; its 12 KB stack is in PSRAM). `esp_http_client` with the certificate bundle (TLS buffers in PSRAM), buffers above 4 KB (PSRAM). After the request is sent, the answer is read with a 1 s socket timeout, so the job reports the time taken ("Drawing your label… 35 s", over WebSocket `job`) and can be cancelled; it gives up after 3 minutes. The response is never held whole: `webutil::JsonStringStream` finds `"b64_json"` across chunk boundaries and `webutil::Base64Decoder` decodes it as it arrives into a PSRAM buffer. A picture that isn't JPEG (`FF D8`) is refused. A web worker writes the candidate (a flash write that turns the cache off may not run on a PSRAM stack).
- **Errors** in plain language: 401 the key; 403 naming verification: organisation verification; 429 limits or credit; 400 moderation or safety: "OpenAI refused this picture. Try changing the style notes."; 5xx; anything else with OpenAI's own message. A 400 about an image it couldn't fetch or download → **once more without references** (to `/generations`, the references sentence removed), then the notice "OpenAI couldn't fetch the original artwork, so this label was made from the description only." No internet (not joined to a Wi-Fi network) is refused before anything is sent.
- **Privacy:** the prompt holds only the collection's details and public artwork URLs. The key (`labels.key`, Secret: write-only) is sent only to `labels.endpoint` and is never logged; neither is the prompt (only the request's length and the collection id).
- **Memory:** the brief is 3.5 KB, just under the size from which allocations go to PSRAM, so long Text settings are kept in buffers of `settings::BIG_TEXT` (4097) bytes and the prompt is built in single allocations; `GET /api/labels/{id}/prompt` costs well under 1 KB of internal RAM.

**Settings** (group `labels`, "Labels"): `labels.key` (Secret), `labels.model`, `labels.quality` (low/medium/high/auto), `labels.refs` (on), `labels.style`, and advanced `labels.endpoint`, `labels.brief` (Text, 8000), `labels.content` (Text, 4000). Console `labels [make <coll> | cancel | prompt <coll>]`.

**The web page** (`pages/labels.js`, `core/labelart.js`): a gallery of the collections (filter, search, select); the label editor at `/labels/<id>` with a preview (guides: fold lines, the spine's flat band, safe areas 2 mm from the edges and 1 mm from the folds, the 3 mm die-cut corners), "As it will look" (the front upright, the spine and back flap turned the right way up) and a CSS 3D floppy; the three ways as tabs (with OpenAI: the editable details, the reference pictures to tick, Use this one / Try again / Discard; copy the prompt: rebuilt live from `before + details + after`, Copy, Download; upload: drop a picture, drag, wheel or pinch to zoom, Fit, Fill, then a 1500 × 1700 JPEG at quality 0.92 and its thumbnail at 0.85 are `PUT`); making labels for several collections with OpenAI in a row (each accepted as it comes); and printing. The Collections list and editor and the Library's disk panel show the collection's label.

**Printing** (`css/print.css`): Avery L7164 on A4 portrait with no margins, as in Avery's Word template (its die-cut shapes): 3 × 4 labels of 63.5 × 71.97 mm, left margin 7.21 mm, column pitch 66.04 mm (2.54 mm gap), top margin 4.60 mm, row pitch 71.97 mm, 3 mm corners. The page chooses the labels and how many of each, the first free position on a part-used sheet, and a printer adjustment (±5 mm in 0.1 mm steps, kept in the browser), loads every picture before calling `print()` (a sheet of 12 is ~10 MB from the drive), and prints a test sheet of outlines and fold lines to hold against a real sheet. Print at **Actual size / 100 %**.

## 18. Front panel: touch logo and drive light

Touching the Commodore logo on the front of the drive changes disks, and a red light shows the drive at work, as on a real A1011. The status LED on GPIO48 (§9) is separate and unchanged. Hardware: copper foil tape behind the case's logo, wired to GPIO1 (`hardware/drive/touch_logo/`), and a Jaycar ZD0230 red 5 × 2 mm LED from GPIO21 to GND with no resistor (the user's choice, tested). Its mounting is in `hardware/drive/drive_module_v2/`. **Neither part is wired to the bench board yet** (29 Nov 2026): the firmware has been tested by simulation and with the bare GPIO1 pin (TEST_PLAN FP1–FP8 are outstanding).

### Touch logo
**Pipeline:** the ESP32-S3's touch sensor (`touch_sens` driver, channel 1) scans by itself every ~5 ms, with its filter and baseline ("benchmark") tracking on → every 20 ms the main loop (`main/touch_logo.*`, core 1; two register reads, no interrupt or callback of ours) takes **delta = smoothed reading − baseline** (a finger raises the reading on the S3, so a touch is positive) → `lib/TouchKey` → actions. It never touches USB or the media lock.
- **Sensor settings:** 500 charge cycles, 0.5–2.2 V, charge speed 7; baseline filter IIR 1/16. The hardware stops tracking the baseline while the reading is above its own threshold, which is set to the release level (2000 until calibrated), so a finger isn't absorbed. Changing that threshold restarts the sensor and the baseline.
- **`lib/TouchKey`:** a touch starts at the touch level (`touch.thresh`) and ends below **70 %** of it (hysteresis).

| Event | When | What the drive does |
|---|---|---|
| Tap | Released after at least `touch.tapMs` (80 ms) and before 1.5 s | What a short BOOT press does: the next disk, through the eject gap. Log `touch logo: tap → next disk` |
| Hold | Still touched at 1.5 s (once per touch) | `touch.hold`: nothing (default) or eject. Log `touch logo: hold → nothing` / `… → eject` |
| Stuck | Still touched at 10 s | Logged (`held for 10 s … check the electrode`); no more events until released. The baseline is restarted from what's there now: it doesn't move while touched, so something left on the logo would otherwise block it until a power cycle. |
| Ignored | A touch during a lockout that lasted `touch.tapMs` | Nothing; logged once (`ignored (a tag just arrived)` / `left`) |

- **Not calibrated** (`touch.thresh` 0): the logo does nothing. Boot logs `touch logo: not calibrated (Settings → Touch logo → Calibrate)`. `touch.enabled` off: nothing either.
- **Lockout:** when an RFID tag arrives or leaves (§16), the touch in progress and any starting within `touch.lockMs` (2 s) is ignored: the user's hand is at the slot. It starts when the drive notices the tag, which for a tag taken away is `rfid.removeMs` (1.5 s) after it was last read.
- **No sensor** (the driver doesn't start): logged; the drive runs without it (`ok: false`).
- **Test mode** (`touch test on`, or the Settings panel; never saved): taps and holds are logged, reported and raise a toast "Logo: tap" / "Logo: hold", and **do nothing else**. It ends after 5 minutes, or when the page leaves the tab.
- **Simulation** (`touch sim <delta> [ms]`, `touch sim noise <pp>`, `touch sim off`; `POST /api/touch/sim`; never saved): replaces the reading with a fixed delta (plus noise, exactly `pp` counts peak to peak). With `ms` it ends by itself, timed on the drive, so checks can make a touch of an exact length.

**Calibration** (`touch cal idle|touch|save|cancel`, `POST /api/touch/calibrate`, or the panel's wizard): two steps of 3 s sampling (150 readings each): nothing touching, then a finger held on the logo. Both are measured from the baseline as it was when the first step began, so a finger that stays on isn't followed. While a calibration is open (until saved, cancelled, or 60 s after its last step) the logo does nothing.
- signal = touch mean − idle mean; noise = idle peak-to-peak; **quality** = signal / max(noise, 1); **touch level** = idle mean + 0.4 × signal (at most 65535).
- **Good:** quality ≥ 8. **Weak:** 4–8 (can be saved; "may miss light touches"). **Too weak:** below 4 (refused: check the tape and its wire). **Unsteady** (refused: "Your finger moved"): the touch readings spread over more than half the signal, and the strongest of them was at least 4 × the noise above idle (so a finger was there for part of the time).
- Save writes `touch.thresh`, `touch.calThresh` (the same: what the sensitivity slider moves around) and `touch.quality`.

**Settings** (group `touch`, "Touch logo"): `touch.enabled` (on), `touch.hold` (nothing / eject), and advanced `touch.thresh` (0–65535 counts; 0 = not calibrated), `touch.calThresh`, `touch.quality` (0–999), `touch.tapMs` (30–500 ms, 80), `touch.lockMs` (0–5000 ms, 2000). Console `touch` (status), `touch watch [s]` (a log line every 100 ms: delta, baseline, touched).

**Settings panel** (`PANELS.touch`): a status line (not calibrated; Good; Weak; sensor not found; test mode), a live meter (the reading, markers at the touch and release levels, a Touching lamp, the raw numbers), **Calibrate…** (the wizard in `core/wizard.js`: Start with hands away; hold a finger and Measure; the result with Save / Try again / Cancel), **Sensitivity** (50–150 % of the calibrated level, "Back to calibrated value"; saved through `PATCH /api/settings`), and **Try the logo** (test mode, with a lamp, the last 8 events and a count for the last minute).

### Drive light
`main/activity_led.*`: LEDC low-speed PWM, 5 kHz, 10 bits on GPIO21, drive strength **`GPIO_DRIVE_CAP_2`** (the S3's default, set explicitly; never `CAP_3`: the LED has no resistor). Every main-loop pass:
- **On** while the computer reads or writes the disk (the same signals that turn the status LED green or red).
- **Off** otherwise: idle, no disk, and **while the drive only saves its cache** to flash or the card (the status LED's dim red).
- No hold time. Brightness `leds.front` (0–100 %, 100; group `leds`, "Lights"); 0 = never on.
- `led` (console): state, brightness, and since boot the number of times it came on and the time it was lit. `led test`, `POST /api/leds/test` or the panel's **Flash the drive light**: 3 flashes (300 ms on, 300 ms off) at the set brightness, then back to mirroring. The panel also has a lamp that mirrors the light.

### Live data
State providers `touch` and `leds` run every 1 s, and **every 100 ms for the clients watching them** (§12, `watch`). API: [web-api.md](web-api.md) "Front panel".
