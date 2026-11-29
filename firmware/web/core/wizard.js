// wizard.js - the step-by-step dialogs.
//
// First-time setup, for a drive that isn't on Wi-Fi yet: welcome, join your Wi-Fi, (where to keep
// disks, once the drive has an SD card), done. Offered by itself when this browser is on the
// drive's setup network (1.2.3.x), no Wi-Fi network is saved and ui.wizardDone is off; About >
// "Run setup again" opens it any time. "Skip setup" is always there. Finishing or skipping sets
// ui.wizardDone, so it isn't offered again.
//
// The touch logo's calibration (calibrateTouch, from Settings > Touch logo): hands away, then a
// finger on the logo, then the result to save or try again. touchMeter() draws the live reading.
import '../components/ard-wifi-join.js';
import { get, patch, post } from './api.js';
import { hasCapability } from './registry.js';
import { store } from './store.js';
import { esc, toast } from './ui.js';
import { live } from './ws.js';

let open = false;

async function markDone() {
  try { await patch('/api/settings', { 'ui.wizardDone': true }); } catch { /* the drive may be changing network */ }
}

/** Opens the wizard if this drive and browser need it. */
export async function offerWizard() {
  try {
    const net = await get('/api/net');
    if (!/^1\.2\.3\.\d+$/.test(net.callerIp || '')) return;
    const s = await get('/api/settings');
    const v = k => s.settings.find(x => x.key === k)?.value;
    if (v('wifi.ssid') || v('ui.wizardDone')) return;
  } catch { return; }
  showWizard();
}

/** Opens the wizard. */
export function showWizard() {
  if (open) return;
  open = true;
  const d = document.createElement('dialog');
  d.className = 'requester wizard';
  d.setAttribute('aria-labelledby', 'wiz-title');
  d.innerHTML = `<div class="req-title" id="wiz-title">Set up your drive</div>
    <div class="req-body"></div>
    <div class="req-buttons">
      <ard-button class="next" tip="Go to the next step.">Next</ard-button>
      <ard-button class="skip" tip="Close setup. You can run it again from the About page.">Skip setup</ard-button>
    </div>`;
  const body = d.querySelector('.req-body'), next = d.querySelector('.next'), skip = d.querySelector('.skip');
  const shell = document.getElementById('shell');
  let joined = null;
  const steps = ['welcome', 'wifi', ...(hasCapability('sd') ? ['storage'] : []), 'done'];
  let i = 0;

  const draw = () => {
    const step = steps[i];
    next.hidden = false;
    skip.hidden = step === 'done';
    if (step === 'welcome') {
      body.innerHTML = `<p>This is your Retro Amiga Drive. It holds your Amiga disk images and gives them to WinUAE or Amiberry over USB, just like a real floppy drive.</p>
        <p>Let's connect it to your Wi-Fi, so you can open this page from any computer or phone at home.</p>`;
      next.label = 'Next';
    } else if (step === 'wifi') {
      body.innerHTML = `<p>Choose your home Wi-Fi network and type its password.</p><ard-wifi-join quiet></ard-wifi-join>
        <p class="wiz-msg" role="status"></p>`;
      next.label = 'Skip this step';
      next.setAttribute('tip', 'Leave the drive on its own setup network for now. You can join Wi-Fi later in Settings.');
      body.querySelector('ard-wifi-join').addEventListener('joined', e => {
        const r = e.detail;
        if (r.ok) { joined = r; markDone(); i++; draw(); return; }
        if (r.pending) body.querySelector('.wiz-msg').textContent = `The drive is still trying to join ${r.ssid}. Wait a moment, then check Settings > Wi-Fi.`;
      });
      body.querySelector('.scan button')?.click();  // start with the list
    } else if (step === 'storage') {
      body.innerHTML = `<p>Your drive has an SD card. Choose where new disks go on the Storage page.</p>`;
      next.label = 'Next';
      next.setAttribute('tip', 'Go to the next step.');
    } else {
      const sd = hasCapability('sd') ? '' : '<p>You can add an SD card later, for many more disks.</p>';
      body.innerHTML = joined
        ? `<p>Done! The drive is on <strong>${esc(joined.ssid)}</strong> at <strong>http://${esc(joined.host || 'amigadrive.local')}</strong> (${esc(joined.ip)}).</p>
           ${joined.fromSetup ? '<p>This setup network turns off in a minute: join your own Wi-Fi on this device, then open that address.</p>' : ''}`
        : '<p>Done. The drive stays on its own setup network; join your Wi-Fi any time in Settings &gt; Wi-Fi.</p>';
      body.insertAdjacentHTML('beforeend', `${sd}<p>Tip: the button on the drive changes disks. Press it for the next disk of a collection; hold it for 1.5 seconds to eject.</p>`);
      next.label = joined ? 'Open it' : 'Finish';
      next.setAttribute('tip', joined ? `Open the drive's page at http://${joined.ip}/.` : 'Close setup.');
    }
  };

  next.addEventListener('click', () => {
    const step = steps[i];
    if (step === 'done') {
      markDone();
      d.close();
      if (joined) location.href = `http://${joined.ip}/`;
      return;
    }
    i++;
    draw();
  });
  skip.addEventListener('click', () => { markDone(); d.close(); toast('Setup skipped. About > Run setup again opens it.'); });
  d.addEventListener('cancel', e => e.preventDefault());  // Escape doesn't lose a half-done join
  d.addEventListener('close', () => {
    open = false;
    if (shell && !document.querySelector('dialog[open]')) shell.inert = false;
    setTimeout(() => d.remove(), 200);
  });
  document.body.append(d);
  if (shell) shell.inert = true;
  d.showModal();
  draw();
}

// ---------------------------------------------------------------- the touch logo

/**
 * A live meter of the logo's reading inside `box`: a bar with a marker at the touch level and a
 * fainter one at the release level, a lamp and the raw numbers. Returns {show(touch, calibrated),
 * preview(level)}: preview draws the marker at a level the drive doesn't have yet (0 = none).
 */
export function touchMeter(box) {
  box.innerHTML = `
    <div class="tm-bar" role="meter" aria-label="Touch reading" aria-valuemin="0" data-tip="What the logo feels now. A touch counts when the bar reaches the bright marker, and ends when it falls below the faint one.">
      <i class="tm-fill"></i><i class="tm-release" hidden></i><i class="tm-thresh" hidden></i></div>
    <p class="lamp-line"><span class="lamp"></span> <span class="tm-word">Not touching</span></p>
    <p class="tm-raw muted"></p>`;
  const $ = sel => box.querySelector(sel);
  let peak = 500, last = {}, calibrated = 0, previewed = 0;
  const draw = () => {
    const d = last, delta = d.delta || 0;
    const level = previewed || d.thresh || 0;
    peak = Math.max(peak, delta);
    // The calibrated signal is 2.5 times its touch level: that's the bar's full width.
    const max = Math.max(calibrated ? calibrated * 2.5 : level ? level * 2.5 : peak, level * 1.2, 1);
    const at = v => `${Math.min(100, Math.max(0, v / max * 100))}%`;
    $('.tm-fill').style.width = at(delta);
    for (const [sel, v] of [['.tm-thresh', level], ['.tm-release', Math.floor(level * 0.7)]]) {
      $(sel).hidden = !v;
      $(sel).style.left = at(v);
    }
    $('.tm-bar').setAttribute('aria-valuemax', String(Math.round(max)));
    $('.tm-bar').setAttribute('aria-valuenow', String(delta));
    const on = !!level && (previewed ? delta >= level : !!d.touched);
    const lamp = $('.lamp');
    if (on) lamp.dataset.on = 'yes';
    else delete lamp.dataset.on;
    $('.tm-word').textContent = on ? 'Touching' : 'Not touching';
    $('.tm-raw').textContent = `reading ${delta} (smooth ${d.smooth ?? 0}, baseline ${d.benchmark ?? 0}), touch level ${level}${d.sim ? ', simulated' : ''}`;
  };
  return {
    show(d, cal = calibrated) {
      if (previewed && d.thresh === previewed) previewed = 0;  // the drive has it now
      last = d;
      calibrated = cal;
      draw();
    },
    preview(level) { previewed = level; draw(); },
  };
}

/** The calibration wizard. */
export function calibrateTouch() {
  if (open) return;
  open = true;
  const d = document.createElement('dialog');
  d.className = 'requester wizard';
  d.setAttribute('aria-labelledby', 'tc-title');
  d.innerHTML = `<div class="req-title" id="tc-title">Calibrate the touch logo</div>
    <div class="req-body">
      <p class="tc-text" role="status"></p>
      <div class="tc-progress tm-bar" role="progressbar" aria-label="Measuring" aria-valuemin="0" aria-valuemax="100" data-tip="How far the 3-second measurement is."><i class="tm-fill"></i></div>
      <div class="tc-meter"></div>
    </div>
    <div class="req-buttons">
      <ard-button class="tc-go" tip="Start measuring.">Start</ard-button>
      <ard-button class="tc-again" tip="Measure again from the beginning." hidden>Try again</ard-button>
      <ard-button class="tc-cancel" tip="Close this and keep the calibration as it was.">Cancel</ard-button>
    </div>`;
  const $ = sel => d.querySelector(sel);
  const text = $('.tc-text'), go = $('.tc-go'), again = $('.tc-again'), bar = $('.tc-progress');
  const shell = document.getElementById('shell');
  const meter = touchMeter($('.tc-meter'));
  const progress = pct => {
    bar.querySelector('.tm-fill').style.width = `${pct}%`;
    bar.setAttribute('aria-valuenow', String(pct));
  };
  let step = 'idle';     // idle, touch, result
  let measuring = false, running = false;  // asked for; seen running on the drive
  let saved = false, result = null;

  const set = (words, button, tip) => {
    text.textContent = words;
    go.label = button;
    go.setAttribute('tip', tip);
    go.disabled = false;
    again.hidden = step !== 'result';
  };
  const draw = () => {
    bar.hidden = step === 'result';
    if (step !== 'result') progress(0);
    if (step === 'idle') {
      set('Keep your hands away from the logo, then press Start. Measuring takes 3 seconds.', 'Start',
        'Measure the logo with nothing touching it.');
    } else if (step === 'touch') {
      set('Now hold one finger flat on the logo, press Measure, and keep holding until the bar fills.', 'Measure',
        'Measure the logo with your finger on it.');
    } else {
      const r = result;
      const word = { good: 'Good', weak: 'Weak', too_weak: 'Too weak', unsteady: 'Unsteady' }[r.grade] || r.grade;
      set(r.message.startsWith(`${word}:`) ? r.message : `${word}. ${r.message}`, 'Save', 'Use this touch level from now on.');
      text.insertAdjacentHTML('beforeend', `<br><span class="muted">Signal ${esc(r.signal)}, noise ${esc(r.noise)}, quality ${esc(r.quality)} (8 or more is good)${r.usable ? `, new touch level ${esc(r.thresh)}` : ''}.</span>`);
      go.disabled = !r.usable;
      go.setAttribute('why', "This measurement can't be used.");
      if (r.usable) meter.preview(r.thresh);
    }
  };
  const measure = async () => {
    measuring = true;
    running = false;
    go.disabled = true;
    go.setAttribute('why', 'Measuring.');
    try {
      await post('/api/touch/calibrate', { step });
    } catch (e) {
      measuring = false;
      go.disabled = false;
      toast(e.message, { level: 'error' });
    }
  };
  const offWatch = store.watch('touch', t => {
    if (!t) return;
    meter.show(t);
    const c = t.cal;
    if (!measuring || !c || c.step !== step) return;
    if (c.progress < 100) running = true;
    progress(c.progress);
    const done = step === 'idle' ? c.progress >= 100 : !!c.result;
    if (!running || !done) return;
    measuring = false;
    result = c.result;
    step = step === 'idle' ? 'touch' : 'result';
    draw();
  });
  const offLive = live('touch');
  const cancel = opts => { if (!saved) post('/api/touch/calibrate', { step: 'cancel' }, opts).catch(() => {}); };
  const leaving = () => cancel({ keepalive: true });
  addEventListener('pagehide', leaving);

  go.addEventListener('click', async () => {
    if (step !== 'result') { measure(); return; }
    try {
      const r = await post('/api/touch/calibrate/save');
      saved = true;
      toast(r.message);
      d.close();
    } catch (e) {
      toast(e.message, { level: 'error' });
    }
  });
  again.addEventListener('click', () => { step = 'idle'; result = null; meter.preview(0); draw(); });
  $('.tc-cancel').addEventListener('click', () => d.close());
  d.addEventListener('close', () => {
    open = false;
    offWatch();
    offLive();
    removeEventListener('pagehide', leaving);
    cancel();
    if (shell && !document.querySelector('dialog[open]')) shell.inert = false;
    setTimeout(() => d.remove(), 200);
  });
  document.body.append(d);
  if (shell) shell.inert = true;
  d.showModal();
  draw();
}
