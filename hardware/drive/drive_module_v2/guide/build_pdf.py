"""Build the bench assembly guide PDF."""
import os
from reportlab.lib.pagesizes import A4
from reportlab.lib.units import mm
from reportlab.lib import colors
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.enums import TA_LEFT, TA_CENTER
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (BaseDocTemplate, PageTemplate, Frame, Paragraph, Spacer, Image, Table, TableStyle,
                                PageBreak, KeepTogether, ListFlowable, ListItem, CondPageBreak)
from PIL import Image as PILImage

HERE = os.path.dirname(os.path.abspath(__file__))
IMG = os.path.join(HERE, 'img')
TH = os.path.join(IMG, 'thumbs')
OUT = os.environ.get('GUIDE_OUT', os.path.join(HERE, '..', 'assembly_guide.pdf'))

pdfmetrics.registerFont(TTFont('DV', '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf'))
pdfmetrics.registerFont(TTFont('DVB', '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'))
pdfmetrics.registerFont(TTFont('DVI', '/usr/share/fonts/truetype/dejavu/DejaVuSans-Oblique.ttf'))
from reportlab.pdfbase.pdfmetrics import registerFontFamily
registerFontFamily('DV', normal='DV', bold='DVB', italic='DVI', boldItalic='DVB')

INK = colors.HexColor('#1d1d1f'); MUTED = colors.HexColor('#5f6368'); ACC = colors.HexColor('#c0392b')
RULE = colors.HexColor('#d0d3d6'); TINT = colors.HexColor('#f3f4f6'); WARN = colors.HexColor('#fdf1ef')

S = {
    'title': ParagraphStyle('title', fontName='DVB', fontSize=24, leading=29, textColor=INK, spaceAfter=4),
    'sub': ParagraphStyle('sub', fontName='DV', fontSize=12.5, leading=17, textColor=MUTED, spaceAfter=10),
    'h1': ParagraphStyle('h1', fontName='DVB', fontSize=16, leading=20, textColor=INK, spaceBefore=2, spaceAfter=6),
    'h2': ParagraphStyle('h2', fontName='DVB', fontSize=12, leading=15, textColor=INK, spaceBefore=8, spaceAfter=4),
    'body': ParagraphStyle('body', fontName='DV', fontSize=10, leading=14, textColor=INK, spaceAfter=4),
    'small': ParagraphStyle('small', fontName='DV', fontSize=8.5, leading=11, textColor=INK),
    'smallm': ParagraphStyle('smallm', fontName='DV', fontSize=8, leading=10.5, textColor=MUTED),
    'need': ParagraphStyle('need', fontName='DV', fontSize=9.5, leading=13, textColor=INK),
    'cell': ParagraphStyle('cell', fontName='DV', fontSize=8.8, leading=11.5, textColor=INK),
    'cellb': ParagraphStyle('cellb', fontName='DVB', fontSize=8.8, leading=11.5, textColor=INK),
    'step': ParagraphStyle('step', fontName='DV', fontSize=10, leading=14, textColor=INK),
}

W_TEXT = A4[0] - 30 * mm


def P(t, st='body'):
    return Paragraph(t, S[st])


def img(path, width=W_TEXT, max_h=None):
    w, h = PILImage.open(path).size
    ih = width * h / w
    if max_h and ih > max_h:
        width, ih = max_h * w / h, max_h
    im = Image(path, width=width, height=ih)
    im.hAlign = 'CENTER'
    return im


def steps(items):
    return ListFlowable([ListItem(P(t, 'step'), leftIndent=14, value=i + 1) for i, t in enumerate(items)],
                        bulletType='1', bulletFontName='DVB', bulletFontSize=10, leftIndent=14, spaceBefore=2)


def boxed(text, bg=TINT, edge=RULE, label='Check'):
    t = Table([[P(f'<b>{label}</b>', 'small'), P(text, 'small')]], colWidths=[18 * mm, W_TEXT - 18 * mm])
    t.setStyle(TableStyle([('BACKGROUND', (0, 0), (-1, -1), bg), ('BOX', (0, 0), (-1, -1), 0.6, edge),
                           ('VALIGN', (0, 0), (-1, -1), 'TOP'), ('LEFTPADDING', (0, 0), (-1, -1), 6),
                           ('RIGHTPADDING', (0, 0), (-1, -1), 6), ('TOPPADDING', (0, 0), (-1, -1), 5), ('BOTTOMPADDING', (0, 0), (-1, -1), 5)]))
    return t


def note(text):
    return boxed(text, WARN, colors.HexColor('#e7b4ab'), 'Note')


def need(text):
    return P(f'<font color="#5f6368"><b>You need:</b></font> {text}', 'need')


def step(n, title, need_txt, images, items, check=None, notes=(), max_h=None):
    if max_h is None:
        max_h = 150 * mm if len(images) == 1 else 88 * mm
    out = [PageBreak(), P(f'<font color="#c0392b">Step {n}</font>  ·  {title}', 'h1'), need(need_txt), Spacer(1, 4)]
    for im in images:
        out.append(img(os.path.join(IMG, im), max_h=max_h))
        out.append(Spacer(1, 3))
    out.append(steps(items))
    for nt in notes:
        out += [Spacer(1, 4), note(nt)]
    if check:
        out += [Spacer(1, 4), boxed(check)]
    out.append(Spacer(1, 8))
    return out


# ------------------------------------------------------------------ page decoration
def deco(c, doc):
    c.saveState()
    c.setFont('DV', 7.5); c.setFillColor(MUTED)
    if doc.page > 1:
        c.drawString(15 * mm, A4[1] - 10 * mm, 'Retro Amiga Drive  ·  Mechanism module v2  ·  Bench assembly guide')
        c.setStrokeColor(RULE); c.setLineWidth(0.5); c.line(15 * mm, A4[1] - 11.5 * mm, A4[0] - 15 * mm, A4[1] - 11.5 * mm)
    c.drawRightString(A4[0] - 15 * mm, 8 * mm, f'{doc.page}')
    c.drawString(15 * mm, 8 * mm, 'Renders from the module CAD (hardware/drive/drive_module_v2), 8 Dec 2026')
    c.restoreState()


doc = BaseDocTemplate(OUT, pagesize=A4, leftMargin=15 * mm, rightMargin=15 * mm, topMargin=16 * mm, bottomMargin=14 * mm,
                      title='Retro Amiga Drive: mechanism module v2 bench assembly guide', author='Retro Amiga Drive project')
frame = Frame(doc.leftMargin, doc.bottomMargin, doc.width, doc.height, id='f', leftPadding=0, rightPadding=0, topPadding=0, bottomPadding=0)
doc.addPageTemplates([PageTemplate(id='p', frames=[frame], onPage=deco)])
story = []

# ------------------------------------------------------------------ cover
story += [Spacer(1, 8 * mm), P('Mechanism module v2', 'title'),
          P('Bench assembly guide for the Retro Amiga Drive load/eject mechanism: build it on the bench, '
            'tune it, then screw the same module into the A1011 case.', 'sub'),
          img(os.path.join(IMG, 'hero.png'), max_h=105 * mm), Spacer(1, 6)]
story += [P('Contents', 'h2'),
          P('Before you start · Printed parts · Bought parts · Steps 0–12 (assembly) · Step 13 (test and tune) · '
            'Wiring · Into the case later', 'body'), Spacer(1, 4),
          boxed('Colours in the pictures: <b>bright</b> = the parts you fit in that step; <b>faded</b> = parts already fitted. '
                '<font color="#c0392b"><b>Red arrows</b></font> show where a part goes. Parts are drawn from the same CAD model as the STLs.',
                label='Key'),
          Spacer(1, 4),
          boxed('Each step says what it needs. Steps 1–6 build the chassis and slider; 7–10 the holder, arm and latch; '
                '11 the RFID reader; 12 the bench stand. Allow an evening, plus print time (~125 g of PLA).', label='Plan'),
          PageBreak()]

# ------------------------------------------------------------------ before you start + printed parts
story += [P('Before you start', 'h1'),
          P('<b>Tools:</b> soldering iron with a heat-set insert tip (or a spare tip) · small vice, clamp or hammer and block '
            'to press pins · hacksaw or rotary tool and a file (cut one pin) · side cutters (spring legs, LED leads) · '
            'screwdriver to suit your M2.5 screws · soldering kit for the LED wires · '
            'candle wax or soft pencil graphite for the sliding faces · optional: kitchen scale to measure forces.', 'body'),
          P('<b>Fits:</b> pins are <b>pressed</b> into fixed parts and <b>turn</b> in moving parts; nothing is clipped. '
            'The modelled holes are 3.00 (press) and 3.30 (turn), slots 3.30 and the arm boss Ø5.1. '
            '<b>Print the fit coupon first</b> (step 0) and only then the rest.', 'body'),
          P('<b>Printing:</b> PLA, 0.4 nozzle, no supports: every part is exported in its print orientation. '
            'Horizontal holes have teardrop tops; that is deliberate.', 'body'),
          PageBreak(), P('Printed parts', 'h1')]
printed = [
    ('fit_coupon', 'fit_coupon.stl', '1', 'as is', 'Print first: 12 fine fit tests, marked by dots (step 0)'),
    ('fit_dovetail', 'fit_dovetail.stl', '1', 'as is', 'Print before the slider: the ridge and three groove gaps (0.35 / 0.45 / 0.55, 1–3 dots); the slider is at 0.45'),
    ('mod_chassis', 'mod_chassis.stl', '1', 'base down', 'Base, dovetail ridge, rear posts, latch bracket'),
    ('mod_front_frame', 'mod_front_frame.stl', '1', 'front face down', 'Lip wall + uprights; notch in the middle for a fingertip'),
    ('mod_slider', 'mod_slider.stl', '1', 'floor down', 'Cam slider with the latch catch tab'),
    ('mod_eject_cap', 'mod_eject_cap.stl', '1', 'back face down', 'Eject button, shaped as the Chinon FZ-354\'s; the pocket in its back takes the tongue'),
    ('mod_eject_cap_tongue', 'mod_eject_cap_tongue.stl', '1', 'flat', 'Eject button tongue: glued into the button, screwed to the slider'),
    ('mod_holder', 'mod_holder.stl', '1', 'flat', 'Disk holder (moves up and down)'),
    ('mod_pivot_bridge', 'mod_pivot_bridge.stl', '1', 'top face down', 'Holds the top of the arm pin and the tops of the spring posts'),
    ('mod_arm', 'mod_arm.stl', '1', 'flat', 'Shutter / eject arm'),
    ('mod_latch_lever_B_neutral', 'mod_latch_lever_A/B/C', '1 each', 'hub face down', 'Latch lever: A ● holds harder, B ●● neutral, C ●●● releases easier. Its finger is a steel pin'),
    ('mod_hook_sleeve', 'mod_hook_sleeve.stl', '1', 'flat', 'Lifts the front spring hook'),
    ('mod_latch_spring_spacer', 'mod_latch_spring_spacer.stl', '1', 'flat', 'Only with the 4.57 × 19 latch spring'),
    ('mod_rc522_tray', 'mod_rc522_tray.stl', '1', 'flat', 'Holds the RC522 MINI under the base'),
    ('bench_fascia', 'bench_fascia.stl', '1', 'front face down', 'Bench only: stand-in for the case front, with a finger scoop under the slot'),
    ('bench_foot_x4', 'bench_foot_x4.stl', '4', 'as is', 'Bench only: stand-ins for the case bosses'),
]
rows = [[P('<b>Part</b>', 'cell'), '', P('<b>Qty</b>', 'cell'), P('<b>Print</b>', 'cell'), P('<b>What it is</b>', 'cell')]]
for th, name, q, orient, what in printed:
    rows.append([Image(os.path.join(TH, th + '.png'), width=20 * mm, height=20 * mm * 400 / 520), P(name, 'cellb'), P(q, 'cell'), P(orient, 'cell'), P(what, 'cell')])
t = Table(rows, colWidths=[25 * mm, 50 * mm, 13 * mm, 26 * mm, W_TEXT - 114 * mm], repeatRows=1)
t.setStyle(TableStyle([('VALIGN', (0, 0), (-1, -1), 'MIDDLE'), ('LINEBELOW', (0, 0), (-1, -1), 0.4, RULE),
                       ('BACKGROUND', (0, 0), (-1, 0), TINT), ('TOPPADDING', (0, 0), (-1, -1), 1), ('BOTTOMPADDING', (0, 0), (-1, -1), 1)]))
story += [t, Spacer(1, 4), boxed('Print in <b>PETG</b>: 6 perimeters, 100 % infill, 245–250 °C, part fan ≤ 30 %. '
                                  'Keep the orientations above: the loads on each part then run along its layers, not across them. '
                                  'The lever\'s finger is a steel pin, so the lever prints hub-face down with its tooth in the layers. '
                                  'Posts that must stand upright (chassis rear posts, joined into a portal frame; latch spring post; holder spring posts; the arm\'s leg post) have gussets or fillets at their roots.', label='Print'), PageBreak()]

# ------------------------------------------------------------------ bought parts
story += [P('Bought parts', 'h1'),
          P('Pins and springs from the RS Components NZ order (26 Nov 2026); screws and inserts from stock. '
            'Spring rates are calculated from the RS datasheet, ±30 %.', 'body')]
hw = [
    ('hw_pin12', 'Dowel pin Ø3 × 12', '13', 'RS 270-552', '4 cam, 2 holder guide, 2 front frame, 2 bench fascia, 1 latch pivot, 1 slider spring, 1 spring anchor'),
    ('hw_pin20', 'Dowel pin Ø3 × 20, mild steel', '2', 'RS 270-568', 'Latch lever finger; arm pivot. Both uncut'),
    ('hw_screw5', 'M2.5 × 5 pan head', '1', 'stock', 'Eject cap'),
    ('hw_screw8', 'M2.5 × 8 pan head', '2', 'stock', 'RC522 tray into the ridge'),
    ('hw_screw6', 'M2.5 × 6 pan head', '4', 'stock', 'Module onto the bench feet (later: the case bosses)'),
    ('hw_insert', 'M2.5 heat-set insert', '6', 'stock', '2 in the chassis ridge, 4 in the bench feet'),
    ('hw_ext_spring', 'Extension spring 6.35 OD × 50.8, 0.71 wire', '1', 'RS 280-111 kit', 'Slider spring, ~0.25 N/mm'),
    ('hw_torsion_spring', 'Torsion spring 7.87 OD, 0.91 wire, legs 31.8', '1', 'RS 280-111 kit', 'Arm spring. <b>Legs trimmed to ~11 mm</b> (step 7)'),
    ('hw_comp_spring', 'Compression spring 4.19 × 24.1, 0.36 wire', '1', 'RS 280-111 kit', 'Latch spring, ~0.16 N/mm (alternative: 4.57 × 19 + printed spacer)'),
    ('hw_led', 'Jaycar ZD0230 red 5 × 2 mm LED', '1', 'Jaycar', 'Drive light. Anode = longer lead → GPIO21; no resistor'),
    ('hw_rc522', 'RC522 MINI (MH-ET LIVE) 37.5 × 25', '1', 'stock', 'RFID reader, right-angle header + Dupont jumper leads'),
]
rows = [[P('<b>Part</b>', 'cell'), '', P('<b>Qty</b>', 'cell'), P('<b>Source</b>', 'cell'), P('<b>Used for</b>', 'cell')]]
for th, name, q, src, use in hw:
    w = 27 * mm
    pth = os.path.join(TH, th + '.png'); iw, ih = PILImage.open(pth).size
    rows.append([Image(pth, width=w, height=w * ih / iw), P(name, 'cellb'), P(q, 'cell'), P(src, 'cell'), P(use, 'cell')])
t = Table(rows, colWidths=[33 * mm, 46 * mm, 11 * mm, 25 * mm, W_TEXT - 115 * mm], repeatRows=1)
t.setStyle(TableStyle([('VALIGN', (0, 0), (-1, -1), 'MIDDLE'), ('LINEBELOW', (0, 0), (-1, -1), 0.4, RULE),
                       ('BACKGROUND', (0, 0), (-1, 0), TINT), ('TOPPADDING', (0, 0), (-1, -1), 1), ('BOTTOMPADDING', (0, 0), (-1, -1), 1)]))
story += [t, Spacer(1, 4),
          P('Also: hook-up wire and heat-shrink for the LED, wax or graphite for the sliding faces. '
            'The pictures of the bought parts are not to the same scale as each other.', 'smallm')]

# ------------------------------------------------------------------ steps
story += step(0, 'Print and check the fit coupon', 'fit_coupon.stl, a few 3 × 12 pins, the torsion spring',
              ['s0.png'],
              ['Print the coupon in the same filament and settings you will use for the module. '
               'Each group runs small to large from the left (the chamfered corner), marked ●, ●●, ●●●.',
               'Push a pin into each <b>vertical hole</b> in the plate (3.25 / 3.30 / 3.35). '
               'Note the one a pin <b>turns freely</b> in without rattling (modelled 3.30) and the one that grips it (modelled 3.30 pressed, 3.35 turning).',
               'Push a pin into each <b>horizontal hole</b> in the wall (3.05 / 3.10 / 3.15): '
               'pick the one that takes it with a firm push and no wobble, your <b>press</b> size (modelled 3.10).',
               'Slide a pin along the <b>slots</b> (3.05 / 3.10 / 3.15): pick the narrowest it runs in freely (modelled 3.10).',
               'Slide the torsion spring onto the <b>bosses</b> (Ø5.65 / 5.70 / 5.75): it should drop on with a little play (modelled 5.75).'],
              check='If any size differs from the modelled one, report it (or change D_PRESS_V, D_PRESS_H, D_RUN, SLOT_W, BOSS_R in '
                    'source/module.py) and re-export the STLs <b>before</b> printing the module.')

story += step(1, 'Inserts into the chassis', 'mod_chassis, 2 × M2.5 heat-set inserts, soldering iron',
              ['s1.png'],
              ['Turn the chassis over.',
               'Heat-set the two inserts into the holes under the dovetail ridge, from below, until they sit flush with the base.',
               'Let them cool before handling.'],
              check='Inserts square and flush: the RC522 tray screws into them in step 11.')

story += step(2, 'Spring anchor pin and hook sleeve', '1 × 3 × 12 pin, mod_hook_sleeve',
              ['s2.png'],
              ['Press a 3 × 12 pin into the anchor hole at <b>y 51</b>: the inner row (towards the middle of the chassis), '
               'fourth hole from the front.',
               'Slide the hook sleeve over the pin until it sits on the anchor boss.'],
              check='The pin stands straight and does not turn. It is a starting point: you may move it in step 13.')

story += step(3, 'Slider: spring pin and eject cap', 'mod_slider, mod_eject_cap + mod_eject_cap_tongue, 1 × 3 × 12 pin, 1 × M2.5 × 5, epoxy',
              ['s3a.png', 's3b.png'],
              ['Press a 3 × 12 pin down through the <b>left rear tab</b> of the slider until it is flush underneath.',
               'Glue the tongue into the pocket in the button\'s back (two-part epoxy holds PETG best), the end <b>without</b> the screw hole in first, '
               'pushed fully home and square. The flat sides of tongue and button are parallel. Let it cure.',
               'Turn the slider over. Slide the eject cap\'s tongue into the socket under the slider\'s front edge.',
               'Screw the M2.5 × 5 through the tongue into the slider. Its head runs in the notch in the base later.'],
              check='The cap sits square to the slider front and does not rock.')

story += step(4, 'Drive light', 'Jaycar ZD0230 LED, side cutters, chassis',
              ['s4.png'],
              ['Mark the <b>anode</b> (the longer lead) with a pen or a bit of tape.',
               'Bend both leads down 90°, about 2 mm behind the flange.',
               'Drop the LED into the pocket at the front-left of the base: lens to the front, body on the pocket floor, '
               'flange in its slot, leads down through the slot.',
               'Solder the wires to the leads under the base later (step 12 lifts the module onto its feet).'],
              notes=['Fit the light <b>before</b> the slider: once the slider is on, the pocket is covered. '
                     'The LED is driven straight from GPIO21 with no resistor (tested).'])

story += step(5, 'Slider onto the dovetail', 'chassis (steps 1–4), slider with cap (step 3), wax',
              ['s5.png'],
              ['Rub a little wax or graphite on the dovetail ridge and the base where the slider runs.',
               'Slide the slider onto the ridge <b>from the front</b>. The eject cap and its screw head run in the notch at the front of the base.',
               'Push it fully back and forward a few times.'],
              check='The slider runs its full travel freely, with no side play that lets it lift off the ridge.')

story += step(6, 'Front frame', 'mod_front_frame, 2 × 3 × 12 pins',
              ['s6.png'],
              ['Set the front frame on the front edge of the base (lip wall across the front, uprights at each end).',
               'Press the two 3 × 12 pins <b>up from underneath</b>, through the base and into the uprights.'],
              check='The front frame is now the slider\'s front stop: the slider still slides, and stops against the lip wall.')

story += step(7, 'Holder: guide pins, arm, spring, bridge', 'mod_holder, mod_arm, mod_pivot_bridge, torsion spring, '
              '2 × 3 × 12 pins, 1 × 3 × 20 pin, calipers',
              ['s7.png'],
              ['Press the two 3 × 12 <b>guide pins</b> through the holder\'s rear wall, so 8 mm sticks out the back.',
               '<b>Trim the torsion spring\'s legs</b> to about 11 mm from the coil centre (next page).',
               'Sit the <b>arm</b> on the washer in the holder\'s rear-right corner, tip pointing towards the disk.',
               'Slide the <b>spring</b> over the arm\'s boss: one leg against the post on the arm, the other against a holder post (next page).',
               'Drop the <b>pivot bridge</b> onto the two tall pegs: the other four post tops go into the groove underneath, '
               'and its lip sits inside the corner of the two tall walls. It sits flat on both wall tops.',
               'Press the 3 × 20 <b>pin</b> down through the bridge and the arm into the holder floor until <b>2.0 mm stands out underneath</b> '
               '(2.7 mm above the bridge: check with the calipers\' depth rod). A groove in the slider floor clears the bottom end; '
               'flush underneath, the top would be too tall for the case.'], max_h=140 * mm)
story += [PageBreak(), P('<font color="#c0392b">Step 7</font>  ·  continued: the arm spring\'s legs', 'h1'),
          P('Seen from above, with the arm at rest and the bridge left off.', 'need'), Spacer(1, 4),
          img(os.path.join(IMG, 's7b.png'), max_h=125 * mm), Spacer(1, 4),
          steps(['Put the <b>moving leg</b> against the post on the arm.',
                 'Put the <b>fixed leg</b> against a holder post. Start with the middle one (109°); the posts run from 79° to 154° '
                 'in 15° steps, and a post further round gives more preload.']),
          Spacer(1, 4),
          note('The kit\'s torsion legs are 31.8 mm long. Full length, the fixed leg would reach the holder\'s rear wall and the '
               'posts behind it. They only need to bear on the posts 7.5 mm from the coil, so cut them to ~11 mm. '
               'Hold the spring in place first and check before you cut.'),
          Spacer(1, 4),
          boxed('The arm swings freely towards the disk and springs back to its rest stop.')]

story += step(8, 'Holder into the chassis, cam pins', 'chassis assembly (steps 1–6), holder assembly (step 7), 4 × 3 × 12 pins',
              ['s8a.png', 's8b.png'],
              ['Push the slider fully <b>forward</b> (against the lip wall).',
               'Lower the holder in, a little forward of its final place, then slide it back so the guide pins enter the vertical slots in the rear posts.',
               'From <b>inside</b> the holder, press the four 3 × 12 <b>cam pins</b> out through the holder walls into the slider\'s cam slots.'],
              check='Holder low with the slider forward. Push the cap: as the slider goes back the holder rises 3 mm and stays up. '
                    'The pins stick out past the slider walls by ~2.5 mm and nothing rubs.')

story += step(9, 'Slider spring', 'extension spring 6.35 × 50.8',
              ['s9.png'],
              ['Hook one end of the spring over the anchor pin, resting on the hook sleeve.',
               'Stretch it back and hook the other end over the slider\'s spring pin.'],
              check='With the slider back (latched later), the spring pulls the slider forward. Aim for 3–5 N latched: '
                    'move the anchor pin forward for more pull, back for less (holes y 37–57).')

story += step(10, 'Latch', 'latch lever B (●●), compression spring 4.19 × 24.1, 1 × 3 × 12 pin, 1 × 3 × 20 pin (uncut); spacer only with the 4.57 × 19 spring',
              ['s10.png', 's10b.png'],
              ['Drop the compression spring into the pocket in the spring post (the block just behind the lever). '
               'If you use the 4.57 × 19 spring instead, put the printed spacer in the pocket first.',
               'On the bench, press the 3 × 20 pin into the lever\'s finger hole from the <b>flat inboard face</b> until it bottoms. '
               '16.4 mm stands out: that is the finger, and it reaches past the disk\'s 45° corner.',
               'Hold the eject cap pressed in (slider back) and lower lever <b>B</b> straight down: the finger drops through the open top of the slider\'s window and the holder\'s notch, '
               'the hub goes between the thrust cheek and the bracket (0.15 each side), and the spring\'s end goes over the peg on its back.',
               'Press a 3 × 12 pin in from the <b>boss face</b> (the outside), through the bracket and the lever hub, flush with the boss. Its tip ends in the cheek\'s pocket without touching it.'],
              check='Push the cap until the holder is up: the lever\'s tooth drops into the notch and holds the slider back. '
                    'Push the lever\'s finger (where the disk will touch it) and the slider snaps forward.')

story += step(11, 'RFID reader (RC522 MINI)', 'RC522 MINI with jumper leads, mod_rc522_tray, 2 × M2.5 × 8, side cutters',
              ['s11a.png', 's11b.png'],
              ['Plug the jumper leads onto the right-angle header first.',
               'The header\'s solder tails stick up on the antenna side. Trim any tail longer than 1.8 mm '
               '(the base has a 2 mm groove for them).',
               'Sit the board on the tray, <b>antenna (printed coil) side up</b> and header end to the rear. '
               'The four pegs go into the two corner holes and the two inner holes at the far end.',
               'Offer the tray up under the base and screw it into the ridge inserts with the two M2.5 × 8.',
               'Run the leads straight back for at least 20 mm before bending them.'],
              check='The board sits flat against the base, under the middle of a loaded disk\'s tag. A thinner PCB may sit with a small gap: that is fine. '
                    'Check the pegs against your board before the full print run.')

story += step(12, 'Bench feet and fascia', '4 × bench_foot, 4 × M2.5 inserts, 4 × M2.5 × 6, bench_fascia, 2 × 3 × 12 pins',
              ['s12.png'],
              ['Heat-set an M2.5 insert into the top of each foot.',
               'Stand the module on the feet and screw it down with the four M2.5 × 6 through the mounting holes.',
               'Solder the drive-light wires to the LED leads under the base (anode → GPIO21, cathode → GND) and insulate them.',
               'Press the two 3 × 12 pins through the fascia into the uprights.'],
              check='The module stands level and the disk path through the fascia slot is clear.')

# ------------------------------------------------------------------ test and tune
story += [PageBreak(), P('<font color="#c0392b">Step 13</font>  ·  Test and tune', 'h1'),
          P('Insert and eject a disk (printed or real) many times. It should go <b>glide → springy resistance → clunk</b> '
            'going in, and <b>firm press → snap → free slide</b> coming out, with the disk ending ~14 mm proud.', 'body'),
          img(os.path.join(IMG, 's13.png'), max_h=120 * mm), Spacer(1, 4)]
tune = [
    ('1', 'Slider spring pull', 'Anchor pin row, y 37–57', 'More pull: forward. Less: back. Aim for 3–5 N with the slider latched. Too much makes the latch hard to release.'),
    ('2', 'Arm preload', 'Fixed leg on holder posts 79°…154°', 'Further round = more push on the disk, a stronger eject and more insertion resistance.'),
    ('3', 'Latch lever', 'Variants A ● / B ●● / C ●●●', 'Slips out on its own: try A. Disk has to push too hard to trip it: try C. Target release under ~2 N at the disk.'),
    ('4', 'RFID read', 'Console <font name="DV">rfid</font> (TEST_PLAN R2)', 'Load a tagged disk: the tag must be read with the disk in, and stop when it is ejected.'),
    ('5', 'Drive light', 'GPIO21', 'Lights while the disk is read or written (firmware plan 15 adds it and a test button in Settings).'),
    ('6', 'Eject feel', 'Wax / graphite', 'Wax the sliding faces if anything drags. Insertion ≤ 6.86 N, eject ≤ 13.73 N (kitchen scale: g × 0.0098 = N).'),
]
rows = [[P('<b>#</b>', 'cell'), P('<b>What</b>', 'cell'), P('<b>Where</b>', 'cell'), P('<b>How</b>', 'cell')]]
for n, a, b, c in tune:
    rows.append([P(f'<font color="#c0392b"><b>{n}</b></font>', 'cell'), P(a, 'cellb'), P(b, 'cell'), P(c, 'cell')])
t = Table(rows, colWidths=[8 * mm, 32 * mm, 44 * mm, W_TEXT - 84 * mm])
t.setStyle(TableStyle([('VALIGN', (0, 0), (-1, -1), 'TOP'), ('LINEBELOW', (0, 0), (-1, -1), 0.4, RULE), ('BACKGROUND', (0, 0), (-1, 0), TINT)]))
story += [t, Spacer(1, 4), boxed('Write the settings that work (anchor hole, preload post, lever variant, measured forces) into the mechanism notes.', label='Record'),
          PageBreak()]

# ------------------------------------------------------------------ wiring + case
story += [P('Wiring', 'h1'),
          P('The RC522 MINI\'s jumper leads and the drive light go to the ESP32-S3 board (pins as in the firmware, docs/DESIGN.md §10). '
            'Everything is 3.3 V: the RC522 must <b>not</b> go on 5 V.', 'body')]
wr = [('RC522 SDA', 'GPIO4', 'J1-4'), ('RC522 SCK', 'GPIO5', 'J1-5'), ('RC522 MOSI', 'GPIO6', 'J1-6'), ('RC522 MISO', 'GPIO7', 'J1-7'),
      ('RC522 IRQ', 'GPIO15', 'J1-8'), ('RC522 GND', 'GND', 'J3-1'), ('RC522 RST', 'GPIO16', 'J1-9'), ('RC522 3V3', '3V3', 'J1-1'),
      ('Drive light anode (longer lead)', 'GPIO21', 'J3-18'), ('Drive light cathode', 'GND', 'any GND')]
rows = [[P('<b>From</b>', 'cell'), P('<b>To</b>', 'cell'), P('<b>ESP32 header pin</b>', 'cell')]] + [[P(a, 'cell'), P(f'<b>{b}</b>', 'cell'), P(c, 'cell')] for a, b, c in wr]
t = Table(rows, colWidths=[70 * mm, 35 * mm, 40 * mm])
t.setStyle(TableStyle([('LINEBELOW', (0, 0), (-1, -1), 0.4, RULE), ('BACKGROUND', (0, 0), (-1, 0), TINT)]))
story += [t, Spacer(1, 6),
          note('The drive light is driven straight from GPIO21 with no resistor (tested). Its firmware (and the touch logo on GPIO1) '
               'is planned in plan/15-front-panel-touch-led.md; until that is built, the LED stays off.'),
          Spacer(1, 10), P('Into the case later', 'h1'),
          steps(['Unscrew the module from the bench feet.',
                 'Pull the bench fascia off and <b>push both fascia pins out of the uprights</b>: they would hit the case wall, '
                 'and the left one sits right behind the touch logo.',
                 'Screw the module onto the case bosses with the same four M2.5 × 6. Nothing else changes.',
                 'Route the RC522 leads and the drive-light wires back to the ESP32 in the rear of the case.']),
          Spacer(1, 6),
          P('The case interface (datum, bosses, front-wall rules, drive-light window, touch logo) is in '
            'hardware/drive/drive_module_v2/README.md.', 'smallm')]

doc.build(story)
print('wrote', OUT)
