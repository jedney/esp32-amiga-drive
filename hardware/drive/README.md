# A1011 drive: case reference and current designs

Everything here is current. Superseded designs are removed; git history keeps them.

| Path | What it is |
|---|---|
| `A1011_reference_1to1.stl` | The A1011 reference model at 1:1 (solid; size and shape only). The datum for everything below. |
| `A1011_reference_preview.png` | A render of the reference model |
| `A1011_reference_photo.jpg` | A photo of a real A1011 |
| `drive_module_v2/` | **The load/eject mechanism module:** bench-tested, then screwed into the case unchanged. It holds the RC522 MINI reader and the drive light. Its README has the print list, assembly, design values and the **interface to the case** (datum, envelope, bosses, front-wall rules). |
| `touch_logo/` | **Touch logo:** the case-wall geometry behind the Commodore logo, the copper electrode, and a bench coupon |

The case itself isn't designed yet. It is designed around the module (see "What the case still needs").

## Reference model
`A1011_reference_1to1.stl` is the original reference model scaled up 3× and turned to print orientation:
- Feet on the bed (Z = 0).
- Front (disk slot) facing −Y.
- Centred on X/Y.

Size: **140.1 W × 215.4 D × 50.9 H mm** (the original was 46.7 × 71.8 × 17.0 mm). It fits the Bambu P1S bed (256 mm).

### Why 3×
No published A1011 dimensions could be found, so the scale was checked against two anchors:
- **Disk slot:** 32.45 mm in the model → 97.4 mm at 3×. A 3.5" disk is 90 mm wide, so this gives about 3.7 mm clearance per side.
- **Depth:** 215.4 mm at 3× vs 215.9 mm for the A1010 (Computer History Museum, catalogue X1611.99E). The A1011 is a redesigned 1010, so similar depth is expected. Width and height differ from the A1010 (155.6 × 69.8 mm), which fits the A1011's redesign.

**Check before committing to the case:** measure a real A1011 if you can get to one. If it differs, rescale uniformly, or per axis if the proportions are off.

## What the case still needs
The reference model is **solid** (1,239 cm³). The case still needs:
- **Shell:** hollowing into a shell, split into top and bottom halves.
- **Module interface** (`drive_module_v2/README.md`, "Interface to the case"):
  - four M2.5 bosses
  - the slot and eject-button openings
  - the front-wall rules: finger scoop ≤ 1.6 mm, decorative line ≤ 1 mm and re-centred on the drive light, drive-light window, touch-logo recess and tape pocket
- **Mounts:** the ESP32, power board, amplifier, SD card board and speaker, in the free rear 79 mm.
  - **SD card board** (Adafruit 4682, from 4 Dec 2026): 25.4 × 22.9 mm, two Ø2.5 holes 20.32 mm apart. The card goes in from the mounting-hole edge and sticks out about 4 mm, so that edge faces a slot in the case wall. Its 7-way cable to the ESP32 must stay short (10–15 cm at most at 40 MHz), with its GND wire alongside the signals. On the bench (5 Dec 2026) the second board passed 1 GB at 40 MHz with the firmware's output timing at 180° (`sd.phase`); the first had a bad D2 line, so check a new board with `sd probe`. Its card detect needs the ESP's pull-up (the board's own didn't work). Worth adding: a P-MOSFET on a spare GPIO switching the card's 3.3 V, so the firmware can power-cycle a card that hangs (a wedged card held D0 low until it was pulled out).
  - **Speaker** (8 Ω, 2 W, 36 mm; the MAX98357A beside it): a **closed chamber behind the speaker**, so the back of the cone can't cancel the front (a bare 36 mm speaker has almost no bass), sealed to the speaker's rim, with **openings in the case in front of it** (a grille of holes or slots). Mount it firmly so it doesn't rattle, and keep it away from the module so the drive sounds don't shake the mechanism. The drive sounds were tuned on the bare speaker: they are tuned again once it is in the case (docs/DESIGN.md §21).

## Decisions
### Drive mechanism
**Chosen 29 Nov 2026:** a printed load/eject mechanism with the feel of a real 3.5" drive, built as a self-contained module (`drive_module_v2/`). Everything that works the mechanism is in the module, so the case can't invalidate the bench tests.

### Touch logo
**Chosen 29 Nov 2026:** touching the Commodore logo changes disks, like the BOOT button.
- **Electrode:** copper tape behind the logo, on the ESP32-S3's touch channel 8 (**GPIO8**; GPIO1 until 4 Dec 2026, when the SD card took it).
- **Case:** the logo recess is 1.40 mm deep, with a 0.30 mm tape pocket behind it.
- **Firmware:** `plan/15-front-panel-touch-led.md`, which includes calibration and a test mode in Settings.
- **Details:** `touch_logo/README.md`.

### Drive light
**Chosen 29 Nov 2026:** a Jaycar ZD0230 red 5 × 2 mm LED on **GPIO21**, with no resistor (tested by the user).
- **When it's on:** while the disk is read or written.
- **Where:** in a pocket in the mechanism chassis, under the reference A1011 LED slot. It shows through a 5.17 × 2.18 mm window in the case front, 0.6 mm lower than the reference slot.
- **Details:** `drive_module_v2/README.md` (case rules, assembly) and `drive_module_v2/activity_led.png`.

### RFID reader position
**Chosen 29 Nov 2026:** inside the drive, under the disk.
- **The board:** an **RC522 MINI** (MH-ET LIVE, 37.5 × 25 mm, right-angle header with jumper leads).
- **Where:** on a tray under the base of the mechanism module, its antenna centred under the tag of a loaded disk, about 12 mm from it.
- **Leads:** the header and jumper leads point to the rear, towards the ESP32.
- **Details:** `drive_module_v2/rc522_mini.png`.

Points that decided the position, and still matter when checking the read (firmware DESIGN §16):
- **Read distance:** RC522 modules typically read cards at a few cm, and small stickers and fobs at less. Measure it with the actual tags (firmware TEST_PLAN R2). Metal near the antenna (the mechanism, screws) shortens it.
- **Which tags:** not chosen yet. NTAG213/215 stickers (7-byte IDs, thin enough for the floppy's label area) or MIFARE Classic cards and fobs (4-byte IDs) both work; only the ID is used.
- **Too far:** if tags are read from too far away (a floppy lying next to the drive), lower *Reader sensitivity* (setting `rfid.gain`).
