# Drive mechanism module v2

Built 29 Nov 2026; reinforced and the eject cap reshaped 30 Nov 2026. The load/eject mechanism as a self-contained module. You test it on the bench, then screw the same parts into the A1011 case.
- **Replaces:** test rig v1 (never printed; removed from the folder, kept in git history). The mechanism and its tuning points are unchanged.
- **New:** the parts are rearranged to fit the case, and all the parts that do the work are now in the module.

`module_preview.png` shows:
- the module on the bench
- the module with a disk pushed fully in
- the module inside a cut-away A1011 (a rough shell made from the reference model)
- the underside, with the RC522 MINI and its header leads

`rc522_mini.png` shows the reader on its tray: the plan view under the base, and a section.

**`assembly_guide.pdf`** is the step-by-step bench assembly guide, with a picture for every step, the printed and bought parts, wiring and tuning.
- Its source is in `guide/`.
- To regenerate it after a design change, run `python thumbs.py`, `python steps.py`, then `python build_pdf.py` in `guide/`.
- It needs `reportlab` and `Pillow`, besides this folder's own requirements.

## What is module and what is case

| Lives in the **module** (tested on the bench, kept for the final build) | Lives in the **case** (designed around the module) |
|---|---|
| Disk holder, arm, slider, latch, springs | Front wall with the slot and button openings |
| **Lip wall**: the lowered disk's trailing edge rests on it (front frame part) | Four bosses with M2.5 inserts at the module's mounting holes |
| **Eject cap** shaped as the Chinon FZ-354's (separate part; restyle it without touching the slider) | LED window (5.17 × 2.18) in the front wall |
| RC522 MINI reader (MH-ET LIVE, 37.5 × 25) on a tray under the base, its antenna centred under the disk's tag | Touch-logo electrode (`../touch_logo/`) |
| **Drive light** (Jaycar ZD0230) in a pocket in the base's front edge | — |

- **Bench only:** `bench_fascia.stl` (a 2.7 mm stand-in for the case front, with the A1011 slot and button openings) and four `bench_foot_x4.stl` (stand-ins for the case bosses).
- **Nothing that works the mechanism depends on the case front.** The case slot is centred on the raised disk and is wider and taller than the disk path.

## Interface to the case
Module coordinates: x = disk x (disk 0–90), y = into the drive (0 = front-frame face), z = 0 at the underside of the module base. Case coordinates as in `A1011_reference_1to1.stl` (centre origin, −Y front, Z = desk):

**case x = x − 44.5  case y = y − 100.3  case z = z + 17.95**

Datum, measured from the reference model:

| Feature | Reference model | Module |
|---|---|---|
| Slot | x −48.25…49.30, z 29.10…37.35 | Raised disk (z 13.6–16.9) centred in it; the disk centre sits on the slot centre |
| Eject button | x 30.95…49.60, z 19.00…26.25, 4.5 proud | Cap shaped as the Chinon FZ-354's: **1.3 mm proud with no disk, 8.3 mm with a disk in** (7 mm stroke) |
| Front face | y −103.2 | Front wall 2.7 thick; the module's front face is 0.2 behind it (case y −100.3) |

**Module envelope** (case coordinates):
- **Footprint:** x −64.5…66.5, y −100.3…28.7. The rear 79 mm, y 28.7…107.7, is free for the ESP32, power board, amp and speaker.
- **Height:** base underside at z 17.95 (desk); the highest point is z 44.4 (pivot bridge, holder raised).
- **Below the base:** only the RC522 tray, the board and its header leads, down to z 12.75, within x −33.0…4.0, y −43.6…18.4. That is over the base pad, where the floor is lowest.
  - The jumper leads leave the header towards the rear and run straight for at least 20 mm (22 kept clear, to case y 18.4).
  - Keep their path to the ESP32 free.

**Clearance to the reference's outer skin** (checked on the meshes):

| Direction | Clearance | Notes |
|---|---|---|
| Sides | ≥ 3.6 mm | 1.6 mm left with 2 mm walls |
| Top | ≥ 6.5 mm | |
| Bottom | ≥ 4.5 mm | Front overhang and side zones; 2.5 mm boss height with a 2 mm floor |
| Front | 2.9 mm | |

**Mounting holes:** M2.5 clearance, screws from the top into case bosses with heat-set inserts.

| Hole | Case x | Case y | Floor under it |
|---|---|---|---|
| Front left | −61.0 | −86.3 | Front overhang |
| Front right | 63.0 | −86.3 | Front overhang |
| Rear left | −61.0 | 19.7 | Side zone |
| Rear right | 64.0 | 24.7 | Side zone |

- All four boss tops are at **z 17.95**. All four sit over the ~13.5 mm underside zones, so the bosses are about 2.5 mm tall over a 2 mm floor.

**Case rules this module needs:**
- **Finger scoop** below the slot centre (reference x −16…16, z ~20…30): the reference cuts it **4.6 mm** deep. The wall behind it must stay in front of case y −100.5, so make the scoop **≤ 1.6 mm deep** (1.1 mm wall), or the module would have to move back.
- **Decorative line** at z 19.3…21.0: 0.73 deep in the reference. It ends in the reference's LED slot, which the reference models 6 mm deep and the drive-light window below replaces. Keep the line ≤ 1 mm deep.
- **Drive light window** (added 29 Nov 2026): **5.17 × 2.18** at case x −43.12…−37.95, z 18.31…20.49, through the wall.
  - The ZD0230's lens (4.97 × 1.98) sits 0.2 behind the front face. The module holds the LED.
  - This replaces the reference's 6.23 × 1.57 slot at z 19.30…20.87. The lens is 0.6 lower: its flange has to stay under the slider, which slides on the base.
  - Re-centre the decorative line on the lens (z ≈ 19.4), so the line still runs into the light.
  - Leave **≥ 2.5 mm** under the module at x −45…−36, y −97…−90 for the LED's leads and their solder joints.
  - Diagram: `activity_led.png`.
- **Touch logo** (reference recess x −66.4…−52.9, z 28.7…41.1): make the recess **1.40 mm** deep (reference 1.87) and cut a **0.30 mm** copper-tape pocket in the wall's inner face behind it. That leaves 1.0 mm of plastic in front of the copper and keeps the tape 0.40 mm clear of the front frame. Details: `../touch_logo/README.md`.
- **Case slot bottom** must be ≤ the module lip (case z 31.05); the reference's 29.10 is fine.
- **When ejected,** the disk stands **14.3 mm** proud of the case front.

## Parts

| File | Qty | Print | Notes |
|---|---|---|---|
| `fit_coupon.stl` | 1 | as is | **Print first.** Fine fit test (1 Dec 2026), 120 × 40 × 30: vertical holes 3.25 / 3.30 / 3.35 in the plate; horizontal holes 3.05 / 3.10 / 3.15 and slots 3.05 / 3.10 / 3.15 in the wall, 16 above the plate; spring bosses Ø5.65 / 5.70 / 5.75 with a 3.30 bore. Small to large from the chamfered corner, marked by 1–3 dots. |
| `fit_coupon_holder.stl` | 1 | as is (floor down) | 36 × 20 × 9.5 (5 Dec 2026). The holder's two horizontal press holes as printed: a 3 mm cam-pin wall (holes 4.0 up) and a 4 mm rear wall (holes 5.0 up) on a 2 mm floor. Each has 3.03 / 3.04 / 3.05 / 3.06 / 3.07, small to large from the chamfered corner, marked by 1–5 dots on the wall tops. The holder is modelled at 3.03 (1 dot), the size chosen on it (6 Dec 2026). |
| `mod_chassis.stl` | 1 | base down | 131 × 129 × 22. Two M2.5 inserts go into the ridge from below (RC522 tray). Has the drive-light pocket in its front edge, and a 2 mm groove underneath for the RC522 header's solder tails (29 Nov 2026). |
| `mod_front_frame.stl` | 1 | front face down | Lip wall + uprights. Pinned on after the slider. |
| `mod_slider.stl` | 1 | floor down | Walls are 4 mm (v1: 5) to save width, and 22 tall (30 Nov 2026; was 20). A 1.8 deep groove in the floor's top, open at its rear end, clears the bottom of the arm pin (4 Dec 2026). Dovetail: 0.25 all round with its flanks parallel to the ridge (v2 left only ~0.03 at the ridge's top corners), and the opening relieved 0.2 per side over its first 0.4 against first-layer squish. Run it **dry**: grease over the slider's ~38 cm² of flat floor drags hard. If it still drags, sand the dovetail's sloping faces (5 Dec 2026) |
| `mod_eject_cap.stl` | 1 | back face down | The Chinon FZ-354's button (measured 30 Nov 2026): 17.56 × 5.56 with sharp corners, tapering 4.9° over the last 6.3 mm to a tip with R1.4 edges and rounded corners. Centred in the case's 18.65 × 7.25 opening (0.55 clear at the sides, 0.85 top and bottom). Two parts since 3 Dec 2026: printed back face down, every visible face prints clean. A blind pocket in the back (10.3 × 2.7 × 5.2) takes the tongue. |
| `mod_eject_cap_tongue.stl` | 1 | flat | 10 × 2.4 × 16.3 bar. Glue 5 mm of it into the button's pocket (epoxy; 0.15 per side for the glue), the end without the screw hole first. Held to the slider by one M2.5 × 5 from below, as before. |
| `mod_holder.stl` | 1 | flat | Rear wall raised to 9.0 so it closes over the guide-pin holes (in v2 their teardrop tips broke through the top at 7.1). Bosses over the four cam-pin holes, a gusset behind the overtravel stop and root fillets on the middle spring posts (30 Nov 2026). Its six pin holes (four cam, two guide) are **3.03**, chosen on `fit_coupon_holder` (6 Dec 2026): 3.10 was loose in its 3–4 mm walls |
| `mod_pivot_bridge.stl` | 1 | top face down | 25.7 × 17.8 × 2.5 (4 Dec 2026; was 20.4 × 11.5 × 2): it covers the tops of both tall holder walls (rear and right), and every hole has ≥ 3.3 of plastic round it (the v2 bridge left 0.12 behind one peg hole and 0.85 in front of the pin). All six spring posts run 1.0 up into a groove underneath, so each is held at both ends. An L-shaped lip 3 deep sits inside the corner of the tall walls (0.1 clear) and locks the bridge square. |
| `mod_arm.stl` | 1 | flat | The leg post is Ø3.5 (was Ø2.4), with a buttress on the side away from the spring leg (30 Nov 2026). |
| `mod_latch_lever_B_neutral.stl` (+ `A_hold`, `C_easy`) | 1 each | hub face down | Narrower than v1. The pivot is 1.4 mm higher so its pin clears the catch tab. **Marked by dimples** on the top face (Ø1.2 × 0.6): A ●, B ●●, C ●●●. **The finger is a 3 × 20 steel pin** (30 Nov 2026): the printed finger snapped between layers. The plates are 1.3 taller to hold it, the hub is R4 and the tooth has a 1.2 fillet. |
| `mod_hook_sleeve.stl`, `mod_latch_spring_spacer.stl` | 1 each | flat | As v1 |
| `mod_rc522_tray.stl` | 1 | flat | Holds the **RC522 MINI** antenna side up against the base. Pegs fit its two corner holes and two inner M2 holes at the end away from the header; a pad sits under the inner hole near the header. The header end overhangs the tray, so the header and its leads run out to the rear. **Check the pegs against your board first.** |
| `bench_fascia.stl` | 1 | front face down | Bench only. Has the drive-light window (29 Nov 2026). |
| `bench_foot_x4.stl` | 4 | as is | Bench only; an M2.5 insert in each |

131 cm³ solid, plus the coupon: about 170 g of PETG at 100 % infill. **Fits** (from the fine coupon, 2 Dec 2026, PETG; `module.py`): pressed pins **3.30** in holes that print vertical and **3.10** (teardrop) in holes that print horizontal, **3.03** in the holder's short horizontal holes; pins that turn **3.35** (all such holes print vertical); slots **3.10**; arm spring boss **Ø5.75**. The second row of spring-anchor holes moved 1.0 inboard so the 3.30 holes don't break into each other.

### Strength (30 Nov 2026)
PLA was too brittle: the lever's finger and the chassis's upright posts broke between layers. Print in **PETG**: 6 perimeters, 100 % infill, 245–250 °C, part fan ≤ 30 % (hotter and slower-cooled layers bond better). Keep the orientations in the table. With those, the loads on each part run along its layers. The parts that still stand across their layers have been reinforced:

| Part | Load | Change |
|---|---|---|
| Latch lever | Disk pushes the finger | Finger is a steel pin, so the lever prints hub-face down and the tooth lies in its layers |
| Chassis: latch spring post | The latch spring pushes back on it at 12.5 above the base | The pocket (Ø5.2) was wider than the 4 mm post: the spring pushed on a 2.5 mm end plate. Now 6 wide, walled on both sides as far as the rear screw allows, 1.5 taller (roof 2.3), gusset in front |
| Chassis: latch bracket | Lever pivot pin | Gusset in front, and a rib along the outboard edge to the spring post: one braced wall |
| Chassis: holder rear posts | Guide pins, sideways | 10 wide (cheeks 3.35 beside the slot, were 2.35), gussets either side and behind; the slots run on into the rear gusset for the pin ends. A tie wall low down and a beam across the tops join the two posts into one portal frame |
| Chassis: slider rear stop | The slider at the end of eject | Gusset behind |
| Chassis: spring anchor boss | Spring pull on the anchor pin | 2 mm wider inboard |
| Front frame: uprights | Fascia pins | Gusset behind each (prints front face down: in-layer) |
| Slider: walls over the cam slots | The cam pins lift and lower the holder | Walls 2 mm taller: 4.75 over each slot (was 2.75) |
| Slider: right wall over the finger window | Handling | 2.0 mm bridge (was 0.8) |
| Holder: rear wall | Guide pins | 9.0 tall: closes over the holes |
| Holder: side walls | Cam pins carry the holder | Bosses over the four cam-pin holes: 4.0 of wall over each (was 1.7) |
| Holder: overtravel stop | The disk hits it at full insert | Gusset behind |
| Holder: spring posts | The spring's fixed leg | Middle four filleted at the root (the end two are the arm's rest stop and clear the arm by 0.03). All six run up into a groove under the pivot bridge: held at both ends |
| Arm: leg post | The spring's moving leg | Ø3.5 and buttressed to z 11 |

## Hardware

| Item | Qty | Where |
|---|---|---|
| Pin 3 × 12 | 13 | 4 cam, 2 holder guide, 2 front frame, 2 bench fascia, 1 latch pivot, 1 slider spring, 1 front spring anchor |
| Pin 3 × 20 (mild steel) | 2 | Latch lever finger; arm pivot. Both uncut |
| M2.5 × 5 pan head | 1 | Eject cap (from below; the head runs in the base notch) |
| M2.5 × 8 + 2 inserts | 2 | RC522 tray into the ridge |
| M2.5 × 6 + 4 inserts | 4 | Module onto bench feet (later: case bosses) |
| Springs | — | As v1: extension 6.35 × 50.8 (slider), torsion 7.87 OD (arm), compression 4.19 × 24.1 (latch) |
| Jaycar **ZD0230** red 5 × 2 mm LED | 1 | Drive light: anode to **GPIO21**, cathode to GND, no resistor (`plan/15-front-panel-touch-led.md`) |

## Assembly
1. **Chassis:** heat-set the two inserts into the ridge from below. Press the front spring anchor pin into hole y = 51 (inner row, fourth from the front) and fit the hook sleeve.
2. **Slider:**
   - Press the spring pin down through the left rear tab, flush underneath.
   - Glue the tongue into the button's pocket first (epoxy, end without the screw hole first, fully home and square) and let it cure.
   - Push the cap's tongue into the socket under the slider's front edge and screw it with the M2.5 × 5 from below.
   - **Drive light first** (it can't go in once the slider is on):
     - Bend the ZD0230's leads down 90° about 2 mm behind its flange. Mark the anode (the longer lead) first.
     - Drop it into the pocket at the front-left of the base, lens forward and leads down through the slot.
     - The body rests on the pocket floor, and the flange sits in its slot.
     - Solder the wires under the base later.
   - Slide the slider onto the dovetail **from the front**; the cap runs in the notch in the base.
3. **Front frame:** set it on the front of the base and press two 3 × 12 pins **up from underneath** through the base into the uprights.
4. **Holder, arm, latch, springs:** as v1.
   - Holder: guide pins in, arm with its spring, bridge (pegs in their holes, post tops in the groove, lip in the corner of the tall walls), 3 × 20 arm pin pressed down through the bridge into the floor until 2.0 mm stands out underneath (2.7 above the bridge).
   - Lower the holder in with the slider forward and slide it back onto the rear posts; cam pins from inside.
   - Hook up the slider spring.
   - Press the 3 × 20 finger pin into the lever from the hub face, flush with it (the 12.6 mm sticking out of the other face is the finger).
   - Latch spring into its pocket, lever in through the windows, 3 × 12 pin from the bracket's outer face.
5. **RC522 MINI:**
   - Plug the jumper leads onto the right-angle header first.
   - The header's solder tails stick up on the antenna side. The base has a 2 mm groove for them: trim any tail longer than 1.8 mm.
   - Sit the board on the tray, **antenna (printed coil) side up and header end to the rear**. The four pegs go into the two corner holes and two inner holes at the far end.
   - Screw the tray up into the ridge with 2 × M2.5 × 8.
   - Run the leads straight back for at least 20 mm before bending them.
6. **Bench:**
   - Heat-set an insert into each foot.
   - Screw the module onto the feet (M2.5 × 6 down through the four mounting holes).
   - Press 2 × 3 × 12 pins through the fascia into the uprights.
7. **Into the case later:** unscrew the feet, pull the fascia off and push both fascia pins out of the uprights (they would hit the case wall, and the left one sits behind the touch logo). Then screw the module to the case bosses. Nothing else changes.

## Design values (checked in the model)
- **No collisions** in 13 positions through a full insert/eject cycle (`source/check.py`).
- **Arm:** meets the disk 22 mm before full depth.
- **Latch:** releases at leading edge y 98.7 (steel finger; 98.5 with the printed one). Hard stop at y 100.0 (1.3 mm margin).
- **Holder:** drops 3 mm over slider travel 6.7 → 1.7. The latch catches at 6.7 mm.
- **Arm pin:** a full 3 × 20, set 2.0 below the holder floor so its top (2.7 above the bridge) stays 3.3 from the case skin with the holder raised. Flush underneath it came within 1.3.
- **Disk at rest after eject:** leading edge y 76.7 (14.3 mm proud of the case face).
- **Estimated forces (unmeasured springs):** insertion 4–5 N (target ≤ 6.86); eject 3.5–5.5 N (target ≤ 13.73).
- **Drive light:** the LED's flange is 0.15 below the slider's underside, and the lip wall is 0.56 above the LED body. Both are clear in every position. The body rests on a 0.41 floor.
- **RC522 MINI:**
  - The antenna's coil (centre ~18.3 mm from the board's far end) sits under the tag's centre, module (26.5, 77.5).
  - The tag is ~12 mm above the antenna when the disk is loaded.
  - The nearest steel is the left cam pins, 14 mm outside the board's edge.
  - The MINI's coil (~30 × 22 mm) is smaller than the classic board's, so check the read on the bench (`rfid` console, TEST_PLAN R2).
  - **Tray:** the board rests on 2.0 mm pads (1.8 mm for the parts underneath). A PCB thinner than 1.6 mm just sits with a small gap under the base.
  - **Header:** the body and Dupont housings take 2.9 mm below the board and 22 mm behind it. Nothing else is there in any position.
  - **Base:** 0.8 mm is left over the tail groove; the slider slides over it.

## Source
`source/`: `module.py` (geometry), `check.py` (collisions through the cycle), `casefit.py` (clearance to `../A1011_reference_1to1.stl`), `export.py` (STLs in print orientation), `render.py` + `zrender.py` (preview), `render_led.py` (the drive-light diagram), `render_rc522.py` (the RC522 MINI diagram), `cadlib.py` (manifold3d helpers). Needs `manifold3d`, `trimesh`, `rtree`, `matplotlib`.
