# esp32-amiga-drive

A 3D-printed, A1011-style external floppy drive for Amiga emulators. Each printed floppy carries an RFID tag: put it on the drive and its disks go in, take it away and they come out. It sounds like a real drive, too: the disk spinning, the head stepping, a disk going out and in.

**Firmware version: see `firmware/version.txt`** (0.1 is the first). An ESP32-S3 presents itself as a **Greaseweazle** USB floppy controller. WinUAE and Amiberry reach it through their built-in **FloppyBridge** plugin, so the Amiga sees an ordinary floppy drive, with real disk changes. Deluxe Paint V installs from the drive's four disks, changing disks with the BOOT button (or, on the finished drive, by touching its logo).

- Design: [docs/DESIGN.md](docs/DESIGN.md)
- Protocol findings and emulation decisions: [docs/greaseweazle-protocol.md](docs/greaseweazle-protocol.md)
- Tests: [docs/TEST_PLAN.md](docs/TEST_PLAN.md)

**Target:** ESP32-S3-WROOM-1 N16R8 on an ePartners ST8002 (DevKitC-1 style, two USB-C ports: UART and native USB).

## Quick start
1. Install **Git LFS** (`git lfs install`, once per machine; the 3D models and test disks are stored with it), then clone: `git clone https://github.com/jedney/esp32-amiga-drive.git`.
2. Install **ESP-IDF 6.1** (`eim install -i v6.1`, or the VS Code *Espressif IDF* extension). Open a **PowerShell** with the IDF environment loaded (`. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1`). Git Bash doesn't work for `idf.py`.
3. `cd firmware` (all firmware commands run there). First time only: `idf.py set-target esp32s3`. The component manager fetches `joltwallet/littlefs` and `espressif/led_strip`.
4. Connect the board's **UART/COM** port and run `idf.py -p COMx build flash monitor` (VS Code: Ctrl+Shift+B).
5. **Disk images**, once: `idf.py -p COMx spiffs-flash`.
   - This writes `data/` (`disks.txt` and `images/`) to the drive's flash. It needs **Python 3.13** (`py install 3.13`; see Notes) and takes about 3.5 minutes.
   - The `dpaint` collection's Deluxe Paint images are commercial software, so they aren't in the repository. They live on the **SD card**: copy your own as `/amiga/images/dpaint/dp5.2_1..4.adf` onto a FAT32 card (`firmware/sdcard/` is a git-ignored folder for the copies that go onto a fresh card), or change `data/disks.txt`.
   - It replaces everything stored on the drive, so `idf.py flash` doesn't do it. That includes the **library** of your disks and collections: the next start builds it again from `data/disks.txt`.
6. **The software catalogue**, once: `idf.py -p COMx amigadb-flash` (about 3.5 minutes; `idf.py build` builds it from `catalogue/amiga_min.json`). Without it everything else works; disks just aren't recognised.
7. Connect the native **USB** port to the emulator PC. It appears as a Greaseweazle serial port (VID:PID 1209:4D69).
8. **WinUAE** (or Amiga Forever): DF0 → Configure FloppyBridge → **Greaseweazle**. Leave FloppyBridge's defaults: COM port auto-detect, Drive A, density Auto. **Amiberry** has FloppyBridge built in.
9. The first collection (`dpaint`, with the SD card in) is inserted at power-up. Press **BOOT** for the next disk.

## Using the drive
**The library and collections.** The drive keeps a **library** of your disks and **collections** (groups of up to 10 disks that belong together, like the disks of one game; the console calls them disk sets). It lives in the drive's own storage (`/db/library.jsonl`), whatever else changes.
- **A fresh drive** fills its library from `data/disks.txt` (flashed with `spiffs-flash`; without it, the firmware's built-in list), adds the firmware's own disks and any other image in `/images`, and keeps it from then on. Each line of `disks.txt` is one collection:
  ```
  dpaint,sd:/amiga/images/dpaint/dp5.2_1.adf,sd:/amiga/images/dpaint/dp5.2_2.adf,sd:/amiga/images/dpaint/dp5.2_3.adf,sd:/amiga/images/dpaint/dp5.2_4.adf
  gamea,builtin:test_a.adf
  ```
  Paths: `/images/<collection>/<file>` (a file in the drive's flash, from `data/images/`; prefix `!` = write-protected), `sd:/<path>` (a file on the SD card), `builtin:<name>` (the test disks TEST_A–D, compiled into the firmware), `embedded:<name>` (an ADF from `diskimages/`, linked into the firmware). Firmware disks are always write-protected.
- **At power-up** the first collection goes in (Settings > Drive > *At power-up*: the first, the last one used, or none). A collection whose disks aren't all there (its card is out) is skipped, and the next one goes in.
- **Deleted** disks and collections go to the **Trashcan** (a page of the admin page, or `trash`), and can be put back until it's emptied. A disk in the drive, or in the collection in the drive, can't be deleted: eject it first.
- The drive works out each disk's size, CRC32, SHA-1 and volume name by itself, a disk at a time, when it isn't busy.
- **Recognising disks:** the drive carries a **catalogue** of 38,846 Amiga titles (games, applications, demos and more) with the CRC32s of 50,843 known disk images. A disk whose CRC32 matches exactly one title is linked to it ("Deluxe Paint V v5.2, disk 2 of 4"); `disk <id>` shows it. Copies that were cracked, trained or changed by saving won't match: the link can be set or cleared by hand (`PATCH /api/disks/<id>`). Console: `catalogue search <text>`, `catalogue lookup <crc>`, `catalogue entry <id>`. The data comes from the LaunchBox Games Database (titles) and TOSEC (disk checksums); the About page credits both.
- `disks.txt` is also the export format: `library export` (or `GET /api/library/export`) writes one, and importing one adds its collections.

Only plain `.adf` files are supported: 880 KB (DD) or 1.76 MB (HD). Disks are stored as AmigaDOS sectors.

**SD card.** A microSD card in the drive's card module holds disk images and label pictures; the library and settings always stay in the drive's own memory.
- **Format:** FAT32 (most cards up to 32 GB come that way). exFAT cards (most over 32 GB) and NTFS aren't readable: the Storage page says so and can **Format card** (it erases it; you type FORMAT to confirm), or format it as FAT32 on a PC.
- The drive uses the folder `/amiga` on the card (`images/`, `labels/`, `trash/`, `backups/`; setting `sd.root`), and finds the card by itself within 3 s of putting it in. Images on the card load in about 0.43 s (0.26 s from the drive's memory), and the Amiga's changes save in milliseconds.
- **Where new disk images go:** Storage settings, *Automatic* (the card while it's in, otherwise the drive's memory), *Drive memory* or *SD card*. **Move all to the SD card / to drive memory** on the Storage page moves the images there (each one checked before its original is deleted).
- **Taking the card out:** use **Safely remove card** first (it saves everything). If you pull it while a disk from it is in the drive, that disk leaves the drive; changes the Amiga made that weren't saved yet are kept in the drive's RAM, and saved as soon as the **same card** goes back in. With another card, the Storage page offers to save them in the drive's memory as a new disk, or to discard them. **They are lost if the drive is switched off first** (the LED stays dim red while they wait).
- **Hardware:** an Adafruit 4682 microSD breakout (3.3 V) in 4-bit SD mode at 40 MHz: CLK 1, CMD 42, D0 2, D1 40, D2 39, D3 41, card detect 38 (high = a card is in). Keep its cable short (10–15 cm) with the GND wire alongside.

**BOOT button (GPIO0):**
- Press: eject the disk, wait 1.5 s with the drive empty so the Amiga notices, then insert the next disk of the set. It wraps from the last disk back to the first.
- Hold for 1.5 s: remove the disk.
- Hold for 10 s: turn on the setup network (below). Your saved Wi-Fi is kept and used again after a restart.
- Holding BOOT while the board resets starts the chip's own bootloader instead (for flashing).

**Touch logo.** Touch the Commodore logo on the front of the drive to change disks, like a press of the BOOT button.
- **Calibrate it first** (it does nothing until you have): the admin page's **Settings > Touch logo > Calibrate…**. Measure once with your hands away, once with a finger held on the logo, then **Save**. It should say *Good*.
- **Try the logo** there shows each tap without changing disks; **Sensitivity** adjusts it; the live meter shows what it feels.
- **Disk reads and the logo:** the computer reading a disk over USB disturbs the logo's reading. The drive measures in short bursts and averages them so that this never looks like a touch (Settings > Touch logo, advanced: *Measurement length* 200, *Smoothing* Strong). Calibrate after changing either. If the logo ever changes disks by itself while a disk is loading, calibrate again: a stronger signal (copper pressed flat, a short wire) leaves more room.
- Holding the logo for 1.5 s does nothing by default; it can eject instead (*When you hold it*).
- It is ignored for 2 s when a floppy's tag arrives or leaves, while your hand is at the slot.
- From the console: `touch`, `touch watch`, `touch cal idle|touch|save`, `touch test on|off`.
- **Hardware:** copper foil tape behind the logo, wired to GPIO 8 ([hardware/drive/touch_logo/](hardware/drive/touch_logo/README.md)).

**Drive light.** A red light on the front is on while the computer reads or writes the disk, like a real A1011. It stays off while the drive only saves changes to its storage (the status LED shows that, dim red). Its brightness is in Settings > Lights (0 turns it off), with **Flash the drive light** to check it (console `led`, `led test`). **Hardware:** a red LED (Jaycar ZD0230) from GPIO 21 to GND, no resistor.

**Drive sounds.** The drive sounds like a floppy drive, through its own speaker. Every sound is made by the drive as it plays (synthesised): nothing is recorded.
- **The disk spinning:** a quiet sound while the computer runs the disk's motor. Settings > Sound > *When it spins* can keep it going all the time a disk is in instead (a little quieter while the computer isn't using it).
- **The head moving,** step by step as the emulator moves it: a separate clonk for each step while a program loads track by track, a buzz for a long jump across the disk. Because files lie in different places on a disk, loading different programs sounds different.
- **Changing disks:** the eject, a pause, then the next disk going in. Every way a disk comes out or goes in sounds the same (button, touch logo, RFID floppy, admin page, console, the SD card taken out).
- **Settings > Sound:** volume, mute, a switch for each sound (spinning, head steps, insert, eject), the spinning's loudness, and **Try it** buttons (Spinning, One step, Long seek, Disk swap). Muted or at volume 0 the amplifier is switched off. Console: `sound` (what it's doing, counters), `sound test spin|step|seek <n>|insert|eject|swap`.
- **Turn off the emulator's own floppy drive sounds** (in WinUAE's and Amiberry's Sound settings, the floppy drive sound emulation for DF0:), or you hear both.
- **FloppyBridge's auto-cache:** with it on, FloppyBridge moves the head to read the whole disk in the background, and you hear that too (a real drive would sound the same). Amiberry has it off by default.
- **Hardware:** a MAX98357A I2S amplifier on 5 V (GAIN not connected) driving an 8 Ω, 2 W, 36 mm speaker: LRC 10, BCLK 11, DIN 12, SD 13. The drive never plays louder than −2 dBFS (about 1 W). The sounds are tuned on a bare speaker; a case will change them, so they get tuned again once it's built.

**RFID floppies.** Each printed floppy carries an RFID tag (an NTAG sticker or a MIFARE card or fob: the drive only reads its ID and never writes to it).
- **Link a tag** on the admin page's **RFID Tags** page: *Link a new tag…*, put the floppy on the drive, choose the collection and which disk it stands for, Save. A tag the drive doesn't know also pops up a message on any page, with *Link it…*. For a game of 3 disks, give each printed floppy its own tag, linked to disk 1, 2 and 3; the BOOT button still changes disks.
- **Put the floppy on the drive:** its collection goes in at its disk after a moment (if that disk isn't in already). **Take it away:** after 1.5 s the disk comes out, but only the one that tag put in: a disk you inserted another way stays. Settings > RFID tags can change both (insert or nothing; eject or keep), the removal delay and the reader's sensitivity.
- From the console: `rfid` (the reader and the tag on it), `rfid tags`, `rfid assign <tag id> <collection> [disk]`, `rfid forget <tag id>`.
- **Hardware:** an RC522 reader module (13.56 MHz), **3.3 V only**, on SPI: SDA/SS 4, SCK 5, MOSI 6, MISO 7, RST 16 (IRQ 15 isn't needed). Without one everything else works; the RFID Tags page shows the wiring.

**Collection labels.** Each collection gets **one label**, for the printed floppy that carries its RFID tag: an Avery **L7164** label (63.5 × 72 mm), stuck on the front below the shutter and wrapped over the floppy's bottom edge onto its back (the spine shows from above in a disk box). The admin page's **Labels** page shows every collection with its label; click one to preview it (with the fold lines and safe areas, folded, and on a floppy) and to get a label in one of three ways:
- **Make with OpenAI:** the drive asks OpenAI's image API to draw it from the collection's details (title, publisher, year, number of disks, from the collection and the catalogue) and, for a title the catalogue has artwork for, the original logo, box art, disk label and screenshot as example pictures (OpenAI fetches them from the LaunchBox image server). It takes up to 2 minutes. **Use this one**, **Try again** or **Discard**. First put your **OpenAI API key** in Settings > Labels: it stays on the drive, can't be read back, and is never logged. **Each picture is charged to your OpenAI account**, and OpenAI may ask you to verify your organisation first. The drive needs internet access (your Wi-Fi). Several collections at once: select them and **Make labels with OpenAI…**.
- **Copy the prompt:** the same description, ready to paste into any AI (with links to the original artwork); **Copy** or **Download as .txt**, then upload the picture it makes.
- **Upload a picture:** any picture, cropped to the label (drag, zoom, **Fit**, **Fill**), saved as a 1500 × 1700 JPEG (600 dpi). Or copy a picture onto the SD card on a PC, into `amiga/labels/<collection>/`: the drive takes it when the card goes back in.
- Labels are JPEG files in `labels/<collection>/` (on the card, or in the drive's memory: Storage settings), and follow their collection when it's renamed.
- **Printing:** **Print…** on the Labels page: choose the labels and how many of each, click the first free label on a part-used sheet, and print with **Actual size / 100 %** (not "Fit to page"). **Print test sheet** prints the outlines and fold lines: hold it against a label sheet to the light, and set the printer adjustment (kept in the browser) if they're off.

You can also change disks from the admin page's **DF0:** page (below): Next disk, choose any disk of the collection, Eject, or Insert another collection.

**Admin page.** The drive serves its own admin page, in the colours of Amiga Workbench 1.3 with the Topaz font (or Workbench 3.1 or high contrast: Settings > Appearance). It works offline and on a phone.

<!-- Screenshot: add docs/img/admin-page.png (the Settings page on a desktop browser) and link it here. -->

- The **screen bar** shows what's in DF0: next to a floppy that lights up like the drive's LED, the USB link to the computer (a USB plug while a computer is connected, a computer while WinUAE or Amiberry is using the drive), the Wi-Fi signal, and a crossed-out power symbol while the drive is still saving a disk the Amiga wrote to: don't switch it off then.
- **DF0:** the disk in the drive (collection, disk k of N, volume name, write protection) and buttons to change it: **Next disk**, **Choose disk**, **Eject**, **Insert…** a collection from the library (searchable), and **Save now** while the Amiga's changes aren't saved yet. Below: whether an emulator is using the drive, the head and motor, a map of the disk's 160 tracks that lights green for reads and red for writes, the files on the disk with its free space, and the drive's counters. Messages pop up when a disk goes in or out.
- **Console:** the drive's log as it happens (filter by source, level or text; pause, clear, download; choose whether every drive operation is logged), and a command line like the AmigaShell's (`1>`; ↑/↓ for earlier commands, Tab to complete), with buttons for common actions and a searchable list of every command.
- **Settings:** every setting of the drive, in tabs (Drive, Touch logo, Lights, Sound, RFID tags, Labels, Wi-Fi, Network access, Time, USB, Log, Admin page and more). Changes save as you make them; "Show advanced settings" shows the rest. **Wi-Fi** scans for networks and joins one; **Network access** edits who may open the page and warns before a change would lock you out.
- **Storage:** how full the drive's memory and the SD card are, the card's details, **Safely remove card**, **Format card**, a speed test, where new disk images go, **Move all** images to the card or back (with a progress bar), changes waiting for a card that was taken out, and a file browser for both (download any file; delete files that aren't disks in the library).
- **RFID Tags:** the tag reader live (ready, the tag on it and what it puts in), **Link a new tag…** (a short wizard), and the tags linked so far (change or forget them). The Collections page shows each collection's tags, with **Link a tag…**.
- **Labels:** each collection's label for its printed floppy: make it with OpenAI, copy the prompt into any AI, or upload a picture; preview it folded and on a floppy; print Avery L7164 sheets (above).
- **Trashcan:** the disks and collections you deleted, with when and how much space they take; **Put back** the ones you select, or **Empty Trashcan** to delete them for good.
- **About:** the firmware version, the drive's health, the licences, **Restart** and **Run setup again**.
- **First setup:** a phone or computer on the drive's setup network is walked through joining your Wi-Fi, and told the drive's new address.
- **Every button and setting explains itself:** hold the mouse over it, or press `?` in the top right and tap anything.
- If the drive goes away (unplugged, restarting), a Guru Meditation band says so until it's back; then the page reloads itself, so a firmware update brings its new page at once.
- Hold the mouse over the disk's name in the screen bar to see every disk of the collection, with `>` at the one in the drive.
- More pages (labels, backups and updates) come with the features they belong to.
- The screen bar's **SD** chip shows the card's free space (or "none", "safe to remove"); click it for the Storage page. The **RFID** chip shows the reader (ready, the collection of the tag on it, a new tag); click it for the RFID Tags page.

**Wi-Fi** (IPv4 only).
- **Open the admin page:** <http://amigadrive.local> once the drive is on your network (or its address, shown by `ip`), or <http://1.2.3.4> from a device on the setup network.
- **First setup:** until the drive has joined your network, it runs its own setup network: **`RetroAmigaDrive`**, password **`retroamigadrive`**. Join it with a phone or PC and the admin page is at **<http://1.2.3.4>**. Phones may say "no internet": that's expected.
- **Join your network** on the admin page (the first-setup steps, or Settings > Wi-Fi), or from the console: `wifi join MyNetwork mypassword` (put a name with spaces in "quotes"). The password is never shown or logged. The drive is then at **<http://amigadrive.local>**, sets its clock from the internet, and turns the setup network off (60 s later, so a page open on it can show the new address).
- If your network can't be reached (wrong password, router off), the setup network comes back within 30 s, and the drive tries your network again every 2 minutes.
- `wifi` shows the state, `wifi scan` lists networks, `wifi forget` clears the saved network, `ip` shows the addresses.
- **Who may open the admin page:** devices on your home network (the private ranges 10.x, 172.16–31.x, 192.168.x) and on the setup network. `net allow` shows the list; `net allow add <range>`, `net allow remove <range>`; `net allow reset` restores the defaults if you lock yourself out.

**Status LED (WS2812 on GPIO48):**

| LED | Meaning |
|---|---|
| Blue (dim) | Disk in, idle |
| Green | Reading |
| Red | Writing |
| Red (dim) | Changes not yet saved (to flash or the SD card), or waiting for an SD card that was taken out: don't unplug |
| Off | No disk |

**Console** (UART port, 115200 baud). Type `help` for the full list, generated from the commands the firmware has.

| Command | What it does |
|---|---|
| `insert <set> [disk]` | Eject any disk and insert disk 1 (or the disk given) of the set |
| `next` / `remove` | Same as pressing / holding BOOT |
| `touch`, `led` | The touch logo and the drive light (above) |
| `status` | Firmware version, set, disk k/N, volume name, cylinder, head, motor, disk change, write protect, unsaved sectors |
| `disks` / `adf` | List the collections (name, id, disks) / show the inserted disk's volume name and root directory |
| `coll [name]`, `disk [id\|search]` | List the collections or show one; show a disk from the library, or search it |
| `trash [empty]` | List the Trashcan, or empty it for good |
| `library stats\|compact\|export\|rescan` | Library counts and journal size; rewrite the journal; print it as `disks.txt`; add image files in `/images` it doesn't know |
| `reload` | Read the library again from storage |
| `get [key\|group]`, `set <key> <value>`, `reset <key>` | Show and change settings (eject gap, sound, ...). Most are saved and kept after a restart; `get` marks the ones that last only until the next restart. |
| `opt trace on\|off\|all` | Print each drive operation (`[evt]` lines); short for `set log.trace ...` |
| `opt gap <ms>`, `opt wp on\|off`, `opt jitter on\|off` | Eject gap, force write protection, add read jitter (short for `set drive.gapMs`, `drive.forceWp`, `drive.jitter`) |
| `log [n]` | The last n lines the drive printed, including `[evt]` lines and ESP-IDF messages |
| `stats`, `sync` | Drive counters / save written sectors to flash now |
| `newdisk <path>`, `seed [force]` | Create an empty image file (`/images/x.adf` or `sd:/amiga/images/x.adf`) / restore the writable TEST_A and TEST_B |
| `sd`, `sd test [MB]`, `sd speed`, `sd eject`, `sd mount`, `sd format FORMAT` | The SD card: its state; a read/write check (256 MB by default, result in the log); a 4 MB speed test; safely remove; use again; erase and format |
| `storage`, `storage move <disk id> sd\|internal`, `ls sd:/…` | Space on both, where new images go; move a disk's file; list the card |
| `labels`, `labels make <collection id>`, `labels cancel`, `labels prompt <collection id>` | The label settings and job; make a label with OpenAI; stop it; what the label's description says |
| `wifi`, `wifi scan`, `wifi join <ssid> [password]`, `wifi forget`, `wifi ap on\|off` | Wi-Fi status and setup (above) |
| `net allow …`, `ip` | Who may open the admin page; the drive's addresses |
| `web` | The admin page server: requests, refused connections, WebSocket clients |

**Adding disks** (the admin page's **Library**):
- **Drag** disk images onto the Library window, or use **Add disks…** / **Add a folder…** (whole folders, and the folders inside them). Plain `.adf`, and `.adz` / `.adf.gz` / `.zip` files with ADFs inside, which the page unpacks itself. `.dms`, `.ipf` and other formats are refused with a note to convert them to ADF first (an IPF the catalogue knows is named: "This is *Worms*, disk 1 of 2, but IPF files aren't supported yet").
- Each file is checked in the browser first: its size, its CRC32, whether the library already has it ("Already in your library as X": **Add anyway** or leave it), and what the **catalogue** says it is ("Deluxe Paint V v5.2, disk 2 of 4"). A disk the catalogue has in several titles (a compilation) gets a choice; one it doesn't know gets **What's this?**, which searches the catalogue starting from the file's TOSEC-style name, then its volume name. Then the files go to the drive one at a time with progress; *Save to* chooses the drive's memory or the SD card.
- **When they are in,** the page offers to **make collections**: disks of one catalogue title become one collection named after it, in disk order (with the library's other disks of that title, and a note about disks still missing); TOSEC-style names (`Title (1991)(Publisher)(Disk 1 of 3)`) and `Title - Disk 2` names are grouped the same way; a single disk can become a one-disk collection.
- **Lots of disks? Fill the card on your computer.** The card is laid out as `amiga/images/<collection>/<disk files>`: copy each game or program into a folder of its own, e.g. `amiga/images/Lemmings/Lemmings (Disk 1 of 2).adf`. Put the card back in the drive: **each new folder becomes a collection** named after it, its disks in order ("Disk 1 of 2" in the names, or the catalogue's numbering, else alphabetical), and loose files in `amiga/images/` become disks without a collection. A toast says what was added. A disk whose file you moved to another folder on the PC is found again by its CRC32. **Rescan storage** on the Library page does the same on demand, and lists disks whose files have gone (**Remove from library**, or leave them). This is the fastest way to add hundreds.
- **The drive keeps the card tidy:** when you make or rename a collection, add a disk to one or take it out, it moves the files into the right folder by itself (never the collection in the drive: those wait until it's out). A disk's file belongs to one collection, so adding a disk that's already in another collection makes a copy of it for the new one (each copy keeps its own saves).
- **New blank disk…** makes an empty, formatted disk (OFS by default, which every Amiga reads; FFS and the international variants too; DD or HD) for game saves.
- Speed: about 0.6 MB/s over Wi-Fi; an 880 KB image then takes about 1 s to save on the SD card, but about 10 s in the drive's memory (flash is erased 4 KB at a time).
- The **Library** page searches and filters every disk (name, title, volume, keywords, collections; where it is, DD/HD, not in a collection, missing, write-protected), as a list or as icons, and acts on a selection: add to a collection, make a collection, move between the drive's memory and the card, write-protect, **download** (the disk in the drive comes with the Amiga's latest changes), delete. A disk's details: name, title, publisher, year, keywords, notes, its catalogue title (change or clear it), where it is, its collections, the files on it, Insert now. **Collections**: the list in order (drag, or the arrows: the first goes in at power-up), and each collection's name, title (autocomplete from the catalogue's 38,846 titles), notes, disks in order, cover, Insert, Duplicate, Delete.
- **Other ways:** put `.adf` files in `data/images/`, list them in `data/disks.txt` and run `spiffs-flash` (this starts a fresh library; `tools/make_test_media.py` regenerates `data/disks.txt`, so add new collections to its `DISKS_TXT` list too). Or `newdisk /images/<name>.adf` (or `sd:/amiga/images/<name>.adf`), insert it, and copy the image in with the Greaseweazle tools: `gw write --format amiga.amigados <name>.adf`.

**Backup, restore and updates** (the admin page's **Maintenance**):
- **Backup:** tick what to keep (settings, passwords and keys, the disk list and collections, label pictures, disk images in the drive's memory, disk images on the SD card; each shows its size) and **Download backup** (a `.tar` file) or **Save backup to SD card** (`amiga/backups/` on the card: best for disk images, which can be gigabytes). Passwords and keys are left out unless you tick them, because the backup then holds them in plain text. The software catalogue is never in a backup.
- **Restore:** drop a backup's `.tar` (or choose one on the card). The page shows which drive it came from, when, and what's in it. **Add to what's here** keeps everything on the drive and adds the backup's disks, collections and tags (anything with the same name or id gets a new one, so nothing is lost); **Replace everything here** makes the drive what the backup says. Nothing changes until the whole backup has arrived; then the drive ejects the disk, restores, restarts, and the page shows what was restored. A damaged backup, or one with a file outside its own folders, is refused with nothing changed. Without the backup's passwords, the drive keeps its own Wi-Fi settings.
- **Firmware update:** drop `firmware/build/esp32-amiga-drive.bin` (made by `idf.py build`). The page checks it's firmware for this drive and shows the versions ("Update from 0.173 to 0.174?"); an older one needs confirming. The drive writes it to its spare firmware slot (about 30 s), restarts, and checks itself for 30 seconds; **if the new firmware doesn't start properly, the drive goes back to the old one by itself** and says so on the About and Maintenance pages. Close the emulator first: the drive restarts. Updates don't change the catalogue or the partition table (flash those over USB). Flashing over USB (`idf.py flash`) stays the normal bench path.
- **Restart**, **Go back to the other firmware**, and **Factory reset** (settings only; settings and library; or everything in the drive's memory, optionally with the drive's folder on the SD card; you type RESET). The catalogue is never erased. After a reset the drive starts its setup network; on the UART, `restore <name.tar> replace` restores a backup from the card.
- Console: `backup` (sizes), `backup sd [parts]`, `backup list`, `restore <name.tar> [merge|replace]`, `factory-reset <settings|library|everything> [sd]`, `ota`, `ota rollback`.

**Setting up a new drive without a browser** (`unattend.ini`):
- On a drive that is set up, **Maintenance → Make a setup file (unattend.ini)** downloads its settings as a text file. Passwords and keys are written as `{PASSWORD}`, and settings still at their defaults have a `#` in front, so you can see them and change them.
- Open it in a text editor, replace every `{PASSWORD}` with the real password or key, change anything else you want, and save it as `unattend.ini` in the root folder of a **freshly formatted FAT32** SD card.
- Put the card in a drive that hasn't been set up (new, or after Factory reset → Settings only) and switch it on. It applies the settings, **formats the SD card** (erasing everything on it, the file and its passwords too), and restarts, joining your Wi-Fi network.
- If something in the file is wrong, the drive changes nothing and writes what's wrong, with line numbers, to `unattend.log` on the card. A drive that is already set up ignores the file and warns you to delete it.
- `firmware/unattend-example.ini` shows every setting with its default. Console: `unattend` (state and the last report), `unattend example`.

## Project layout
| Path | What |
|---|---|
| `firmware/` | The ESP-IDF project. Run `idf.py`, `pio` and the tools from here. |
| `firmware/version.txt` | Firmware version (read by ESP-IDF; shown by the banner and `status`) |
| `firmware/CMakeLists.txt`, `sdkconfig.defaults`, `partitions.csv`, `dependencies.lock` | N16R8 flash/PSRAM, two 3 MB app slots (OTA) + 5.3 MB LittleFS + the 4.6 MB catalogue partition, the `spiffs-flash` and `amigadb-flash` image targets, pinned component versions |
| `firmware/catalogue/` | The catalogue's source data (`amiga_min.json`, Git LFS), its README (sources, rebuilding, attribution) and `fold-vectors.json` (search-key examples) |
| `firmware/sdcard/` | Not in git: a mirror of what goes onto a fresh SD card (`amiga/images/dpaint/dp5.2_1..4.adf`) |
| `firmware/main/` | Firmware: `gw_device.*` (Greaseweazle device; its task owns USB), `usb_dwc2.*` (the USB controller), `media.*` (collections in the drive, images, PSRAM write-back cache), `sdcard.*` (the SD card), `storage.*` (both volumes, moves), `catalogue.*` + `api_catalogue.cpp` (the software catalogue: mapped for each use, console, API), `library_store.*` (the library: journal, Trashcan files, background disk checks), `console.*` (command registry), `drive_cmds.*` (drive and storage commands), `settings_nvs.*` (settings in NVS), `logtee.*` (log ring), `net.*` + `net_dns.*` (Wi-Fi, setup network, captive DNS, mDNS, time), `web.*` + `web_ws.*` + `webui.*` + `api_*.cpp` (the admin web server, its WebSocket hub, menu manifest and JSON API; `api_drive.cpp` the DF0 page's API and disk toasts, `api_library.cpp` disks, collections and the Trashcan, `api_upload.cpp` uploads, blank disks, downloads and the storage rescan, `api_storage.cpp` storage and the SD card), `button.*`, `status_led.*`, `drive_log.*` (event log), `sound.*` + `audio_out.*` + `api_sound.cpp` (the drive sounds: the sound task, the I2S output, the API), `rfid.*` + `api_rfid.cpp` (the RFID reader, what tags do, its API and page), `backup.*` + `ota.*` + `api_maint.cpp` (backups, restores, the factory reset, firmware updates with rollback; the Maintenance page), `main.cpp` (wiring). `idf_component.yml` pins the dependencies. |
| `firmware/lib/` | Plain C++ libraries, unit-tested on the PC: `GwProtocol` (the Greaseweazle protocol), `GwUsb` (Greaseweazle's USB stack, ported), `AmigaMfm` (MFM tracks, PLL, flux codec, AmigaDOS directory reader), `DiskSet` (disk sets, changer, button), `Library` (the library of disks, collections and tags: journal, search, `disks.txt` import/export; what a file name says: title, disk n of N), `AdfFormat` (CRC32, SHA-1, blank formatted disks), `EventLog`, `BuiltinMedia`, `Settings` (settings registry), `LogRing` (log line ring), `IpAllowlist` (who may open the admin page), `WebUtil` (the captive DNS reply; URL, route and Host/Origin checks for the web server), `StoragePaths` (the internal and SD card path scheme, safe file names), `AmigaDb` (the catalogue reader: CRC lookup, title search), `Rc522` (the RFID reader's driver: tag IDs), `RfidTracker` (a tag arriving and leaving), `Tar` (the backups' tar writer and reader), `DriveSynth` (the drive sounds' synthesiser) |
| `firmware/web/` | The admin web page (ES modules, custom elements, CSS; no framework), packed into the firmware at build time (`tools/pack_web.py`, which runs `tools/check_web.py`: every control has a tooltip, and with Node.js installed every script parses). How to extend it: `docs/WEB_UI.md` |
| `firmware/include/builtin_media.h` | Test disks TEST_A–D compiled into the firmware (generated) |
| `firmware/data/` | What `spiffs-flash` puts on the drive: `disks.txt` (imported into a fresh library), `images/` |
| `firmware/diskimages/` | Optional ADFs linked into the firmware as `embedded:<name>` |
| `firmware/testdisks/` | Reference copies of TEST_A–D |
| `firmware/platformio.ini`, `firmware/test/` | Host unit tests only: `pio test -e native` |
| `firmware/tools/make_test_media.py` | Regenerates the test disks, `builtin_media.h` and `data/disks.txt` |
| `firmware/tools/latency_probe.py` | Measures how fast the drive answers Greaseweazle commands over USB, and checks every stream (tests L1, L2; `--dump` saves corrupt streams) |
| `firmware/tools/build_amigadb.py`, `test_build_amigadb.py` | Builds and checks the catalogue file `build/amigadb.bin` from `catalogue/amiga_min.json` (Python standard library) |
| `firmware/unattend-example.ini`, `firmware/tools/make_unattend_example.py` | Every setting as an unattended-setup file, at its defaults; made from the drive's own `GET /api/settings/unattend.ini?example=1` (run it after adding a setting) |
| `firmware/tools/webtest.py`, `webdev.py` | Checks the web API and UI files on the board (W1–W64; W61 deploys the current build by OTA); serves `web/` from disk for UI work, against the drive or mock data |
| `firmware/tools/check_web_logic.mjs` | Checks the web page's copies of the drive's rules (the catalogue's search key, the file-name parser, CRC32) against the shared vectors (Node) |
| `firmware/tools/make_icons.py`, `icons.txt` | The web UI's 16 × 16 pixel-art icons |
| `firmware/tools/usb_check.ps1`, `usb_trace.ps1`, `usb_trace_analyse.py` | Independent SourceBytes/flux integrity checker; elevated Windows USB metadata capture and exact received/cancelled byte accounting |
| `docs/web-api.md` | The web API: guards, errors, endpoints, WebSocket messages |
| `docs/WEB_UI.md` | The web UI: adding a setting, command, live data or page; themes; components; tips |
| `docs/usb-packet-loss.md` | Issue #1: current diagnosis, default firmware workaround, saved compatibility override, validation and limitations |
| `hardware/drive/` | A1011 reference model at 1:1, the load/eject mechanism module (`drive_module_v2/`) and the touch-logo electrode (`touch_logo/`). Its README indexes them and lists what the case still needs. |
| `hardware/floppy/` | The printed floppy disk parts (STL, via Git LFS) |
| `docs/` | Design, protocol findings, test plan |
## Notes
- **Versions:** plain ESP-IDF 6.1.0 (no Arduino), with the `joltwallet/littlefs`, `espressif/led_strip`, `bblanchon/arduinojson` (ArduinoJson 7: header-only, MIT, no Arduino dependency) and `espressif/mdns` registry components.
- **USB stack:** a port of the Greaseweazle firmware's own USB stack (`firmware/lib/GwUsb`, `firmware/main/usb_dwc2.*`), not TinyUSB. It enumerates exactly like a real Greaseweazle, and one task owns the controller. The ESP32-S3's USB FIFO RAM is 200 words, not the 256 often assumed; see protocol doc §6.1.
- **USB packet loss — resolved for the default configuration:** Windows `usbser.sys` can discard received bytes when receive-buffer flow control cancels a partly filled USB read ([Issue #1](https://github.com/jedney/esp32-amiga-drive/issues/1)). **Current firmware 0.52 defaults to 63-byte payloads**, with the endpoint maximum still 64 and the Greaseweazle serial bytes unchanged. No pacing gaps are inserted in this mode. The transport passed **over 1.1 GB** of checks on 0.49, including scans/ping and delayed readers; 0.52 adds verified saved-setting behaviour and fresh integrity checks. Timing delays and a ZLP after every full packet both failed. See the [diagnosis, evidence and compatibility limits](docs/usb-packet-loss.md). This is a firmware workaround; Windows and the optional full-64 mode are not repaired.
- **Saved USB compatibility setting (0.52):** 63-byte payloads are the default. From the UART console, `usb packet 64` switches to full 64-byte payloads and saves the choice across restarts; `usb packet 63` switches back and saves it. Close the emulator before changing it. `get usb.packet` shows the selection, and `reset usb.packet` restores the 63-byte default. This fallback remains available for other hosts; 64-byte mode can still encounter the diagnosed Windows loss.
- **USB identity:** the drive uses Greaseweazle's own VID:PID and the product string `Greaseweazle`, so FloppyBridge's auto-detect finds it with no configuration. Revisit this before any distribution (protocol doc §6).
- **Writes:** inserted images are held in PSRAM. Changes are saved to flash 1.5 s after the Amiga stops writing (a save takes 2–8 s), because writing to flash directly is too slow for FloppyBridge's 2.2 s timeout. A power cut while the LED is dim red loses those changes; the image file itself is never left half-written.
- **LittleFS image:** `spiffs-flash` uses `littlefs-python` at the version `joltwallet/littlefs` pins. That package has no Windows wheel for Python 3.15, which is the IDF's Python here. So the build runs it in `build/littlefs_venv`, made from Python 3.13 (`py install 3.13`, or pass `-DLITTLEFS_PYTHON=<python>`).
- **USB ports:** the native port runs the Greaseweazle device (one CDC serial interface; Windows uses its built-in driver). Flashing and the console use the UART port.
