# Touch logo: change disks by touching the Commodore logo

Designed 29 Nov 2026. Touching the logo on the front of the drive does what a press of the BOOT button does (next disk). It uses the ESP32-S3's own capacitive touch sensor: a piece of copper tape behind the logo, wired to one GPIO. There are no extra parts and nothing shows from the front.

**Status:** case geometry, bench coupon and firmware done (calibration wizard and test mode in Settings → Touch logo). **Not yet tried together:** no electrode has been wired to the board.

![Electrode behind the logo and section through the wall](touch_logo.png)

## ESP32-S3 touch (checked against Espressif's ESP-IDF documentation)
- Touch channels 1–14 are GPIO 1–14. Channel 0 is internal (the denoise channel), with no pin.
- In ESP-IDF 6.x the driver is `touch_sens` (`driver/touch_sens.h`, component `esp_driver_touch_sens`). The ESP32-S3 is touch hardware version 2.
- Only channel 14 can be the waterproof **shield** channel.
- Of GPIO 1–14 on this drive, these are **in use:**
  - RFID: 4–7
  - SD card: 10–13
  - Strapping pin: 3
- **Free touch pins: 1, 2, 8, 9, 14.**

**Pin: GPIO 1 (touch channel 1).** Reasons:
- It isn't a strapping pin.
- On the usual N16R8 DevKitC-1 layout it sits on the other header from the SPI pins (beside RX and GPIO 2).
- It leaves GPIO 14 free in case a shield is ever wanted.

`firmware/main/pins.h` has it as `TOUCH_LOGO` (DESIGN §10). The drive light takes GPIO21.

## Case rules
All in case coordinates (`../A1011_reference_1to1.stl`). `source/touch_logo.py` models them.

**The reference logo** (Commodore "C=" in a square recess):
- Recess: x −66.38…−52.89, z 28.65…41.10 (13.5 × 12.45 mm).
- Depth: 1.87 mm.
- The artwork stands 1.10 mm proud of the recess floor.

**Problem:**
- With the 2.7 mm wall the module datum assumes, the reference depth leaves only 0.83 mm of plastic at the recess floor.
- The module's front frame is 0.2 mm behind the wall, so there's no room for the electrode behind it.

**What the case does instead:**

| Feature | Value | Why |
|---|---|---|
| Front wall | 2.7 mm (inner face y −100.49), unchanged | Module datum |
| Logo recess depth | **1.40 mm** (reference 1.87). The artwork keeps its 1.10 mm relief, so its face sits 0.30 mm below the front face. | Leaves room for the pocket and keeps 1.0 mm of plastic in front of the copper |
| Tape pocket in the wall's inner face | **0.30 mm** deep. x −67.37 (open to the side-wall gap)…−52.59, z 27.60…42.15. | Locates the tape, and keeps it 0.40 mm clear of the module, so fitting the module can't scrape or peel it |
| Plastic between finger and copper | **1.0 mm** at the recess floor, 2.1 mm at the artwork, 2.4 mm round the logo | Espressif recommends a plastic cover of 3 mm or less. Thinner gives a bigger signal. |
| Wall printing | Solid (perimeters only, no infill) behind the logo | Air in the cover weakens the signal |

**Nothing changes in the module.**
- `check_touch.py` checks the tape against every module part in all slider and holder positions: no overlap.
- The front frame's left upright ends up directly behind the tape. It is plastic, which is fine.
- **Push the bench fascia's steel pins out of the uprights** before the module goes into the case. The left pin hole is right behind the logo, and both pins would hit the case wall anyway.

**Keep clear of the electrode:**
- Metal: screws, inserts, the speaker.
- Other wiring: SD card, RFID, I2S.

## Electrode and wiring
- **Copper foil tape with conductive adhesive** (about 0.06–0.09 mm thick; 25 mm wide is easiest to cut). Aluminium tape can't be soldered.
- **Cut one L-shaped piece:**
  - A 14 × 14 mm square (x −66.9…−52.9, z 27.9…41.85).
  - A 5 mm wide tail from its left edge at z 32.4…37.4.
  - The tail runs to the side wall, round the inside corner, and about 15 mm back along the side wall's inner face.
- **The square stops at the logo's right edge** (x −52.9). It doesn't reach towards the slot, 4.6 mm away, so fingers guiding a disk are less likely to count as a touch.
- **Stick it down hard.** Burnish it with a fingernail or a spoon: any air gap costs sensitivity.
- **Solder the wire to the tail** in the 2.9 mm gap between the module and the left side wall. A quick touch with the iron is enough. Solder it before sticking the tape down if that's easier.
- **The wire:**
  - Thin single core (30 AWG wire-wrap is ideal).
  - As short as the ESP32's position allows (aim for under 15 cm).
  - Routed along the side wall, away from the SD card, RFID and I2S wiring and the RC522 antenna.
  - Fixed in place with clips or tape. A wire that moves changes the reading.
  - If the case halves come apart, put a small connector near the electrode.
- No resistor, no ground plane and no other parts are needed.

## Bench coupon
`stl/touch_logo_coupon.stl`:
- **What it is:** the case's front-left corner around the logo, 21.5 × 22 mm of front wall and 17 mm of side wall. It has the 1.40 mm recess, the artwork, the 0.30 mm pocket and the exact wall thicknesses above.
- **Printing:** it prints **standing up** (as exported), the way a case wall prints. Print it in the case material.
- **Testing:** stick the electrode in it and wire the tail to GPIO 1 on the bench board. Then use it to set the touch threshold before the case exists. It also shows whether the 1.0 mm floor is stiff and opaque enough in your filament.

## Firmware
Built (DESIGN §18; firmware 0.107). **Not yet tried with a real electrode:** on the first try, watch `touch watch` and check that a finger raises the reading.
- **A tap** does what a BOOT press does (next disk in the collection). Holding for 1.5 s does nothing, or ejects (setting `touch.hold`).
- **The logo is ignored for 2 s after an RFID tag arrives or leaves:** hands are at the slot then.
- **It does nothing until it has been calibrated.**
- **Drift:** the sensor tracks its own baseline, so slow drift with temperature and humidity is handled.
- The pin is `TOUCH_LOGO = GPIO_NUM_1` in `firmware/main/pins.h`. The drive light is on GPIO21.

### Calibrating (on the coupon, then again in the case)
1. Open the admin page: **Settings → Touch logo → Calibrate…**.
2. Hands away from the logo, press **Start** (3 s).
3. Hold one finger flat on the logo, press **Measure**, and keep it there until the bar fills (3 s).
4. The result should say **Good**; press **Save**.
   - **Weak** works but may miss light touches: check that the tape is burnished down.
   - **Too weak**: check the tape is flat against the plastic and its wire reaches GPIO 1.
5. Press **Try the logo** and touch it: each tap shows in the list without changing disks. Adjust **Sensitivity** if needed.

On the console: `touch` (state), `touch watch` (live readings), `touch cal idle|touch|save`.

## Source
`source/`:
- `touch_logo.py`: geometry. `python touch_logo.py` writes `stl/`.
- `check_touch.py`: wall thicknesses, and tape clearance to the module in every position.
- `render_touch.py`: the diagram.

They use `../drive_module_v2/source/` and `../A1011_reference_1to1.stl`.
