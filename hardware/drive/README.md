# A1011 reference model, scaled to 1:1

`A1011_reference_1to1.stl` is your reference model scaled up 3× and turned to print orientation:
- Feet on the bed (Z = 0).
- Front (disk slot) facing −Y.
- Centred on X/Y.

Size: **140.1 W × 215.4 D × 50.9 H mm** (the original was 46.7 × 71.8 × 17.0 mm). It fits the Bambu P1S bed (256 mm).

## Why 3×
No published A1011 dimensions could be found, so the scale was checked against two anchors:
- **Disk slot:** 32.45 mm in the model → 97.4 mm at 3×. A 3.5" disk is 90 mm wide, so this gives about 3.7 mm clearance per side.
- **Depth:** 215.4 mm at 3× vs 215.9 mm for the A1010 (Computer History Museum, catalogue X1611.99E). The A1011 is a redesigned 1010, so similar depth is expected. Width and height differ from the A1010 (155.6 × 69.8 mm), which fits the A1011's redesign.

It also has room inside for a standard 3.5" mechanism (101.6 W × 25.4 H × ~145 D mm).

**Check before committing:** measure a real A1011 if you can get to one. If it differs, rescale uniformly, or per axis if the proportions are off.

## Limits
The model is **solid** (1,239 cm³), so it's only a size/shape reference. It still needs:
- hollowing into a shell, split into top and bottom halves
- mounts for the mechanism, ESP32, RFID antenna and speaker
- a working eject button

### RFID reader position (open)
The firmware reads the tag in each printed floppy with an RC522 module (13.56 MHz, 3.3 V; firmware DESIGN §16). Where its antenna goes isn't designed yet. To decide:
- **Where the floppy sits when it's read:** flat on top of the case over the antenna, or inside the slot with the antenna beside it. The tag's place in the printed floppy follows from that.
- **Read distance:** RC522 modules typically read cards at a few cm, small stickers and fobs at less. Measure it with the actual tags (firmware TEST_PLAN R2) and keep the plastic between antenna and tag well inside it. Metal (the mechanism, screws) near the antenna shortens it.
- **Which tags:** not chosen yet: NTAG213/215 stickers (7-byte IDs, thin enough for the floppy's label area) or MIFARE Classic cards/fobs (4-byte IDs). The firmware reads either; only the ID is used.
- If tags are read from too far away (a floppy lying next to the drive), lower *Reader sensitivity* (setting `rfid.gain`).
