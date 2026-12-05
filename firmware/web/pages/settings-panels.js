// Settings panels: what some settings groups show above their generic form (the Settings page
// draws them). Each entry: {skip: keys the panel draws itself, build(box, form) -> {show(page)}}.
// show() runs every time the tab is shown; watches made with page.watch() end when it's hidden.
//   wifi   status, scan and join, forget the network
//   net    this browser's address and an allowlist editor that warns before a lockout
//   sound  Try it buttons (spinning, a step, a long seek, a disk swap); a note when it's silent
//   drive  a warning under eject gaps FloppyBridge can miss
//   time   the drive's clock and whether it's set
//   touch  the touch logo: status, live meter, calibration wizard, sensitivity, test mode
//   leds   the drive light: a lamp that mirrors it, and a flash test
import '../components/ard-wifi-join.js';
import { get, patch, post } from '../core/api.js';
import { addSaveCheck, loadSettings } from '../components/ard-settings-form.js';
import { debounce, requester, esc, toast } from '../core/ui.js';
import { live } from '../core/ws.js';
import { calibrateTouch, touchMeter } from '../core/wizard.js';

// ---------------------------------------------------------------- addresses
export function ipToInt(s) {
  const p = String(s).split('.');
  if (p.length !== 4 || !p.every(x => /^\d{1,3}$/.test(x) && +x <= 255)) return null;
  return ((+p[0] << 24) | (+p[1] << 16) | (+p[2] << 8) | +p[3]) >>> 0;
}
export function parseRange(cidr) {
  const [base, bits = '32', extra] = String(cidr).trim().split('/');
  const n = Number(bits), b = ipToInt(base);
  if (extra !== undefined || b === null || !/^\d{1,2}$/.test(bits) || n > 32) return null;
  const mask = n === 0 ? 0 : (0xFFFFFFFF << (32 - n)) >>> 0;
  return { base: (b & mask) >>> 0, mask, bits: n };
}
export function inRange(ip, cidr) {
  const a = ipToInt(ip), r = parseRange(cidr);
  return a !== null && r !== null && ((a & r.mask) >>> 0) === r.base;
}
const allowedBy = (ip, list, always) => ip?.startsWith('127.') || [...always, ...list].some(r => inRange(ip, r));

const KNOWN = {
  '10.0.0.0/8': 'large home and office networks',
  '172.16.0.0/12': 'office networks and some routers',
  '192.168.0.0/16': 'home networks (most routers)',
  '1.2.3.0/24': "the drive's own setup network",
};
function describe(cidr) {
  const r = parseRange(cidr);
  if (!r) return 'not a valid range';
  const norm = `${[24, 16, 8, 0].map(s => (r.base >>> s) & 255).join('.')}/${r.bits}`;
  if (KNOWN[norm]) return KNOWN[norm];
  if (r.bits === 32) return 'one computer or phone';
  if (r.bits === 0) return 'every address (no protection)';
  return `${(2 ** (32 - r.bits)).toLocaleString()} addresses`;
}

async function lockoutOk(list) {
  let net;
  try { net = await get('/api/net'); } catch { return true; }
  if (allowedBy(net.callerIp, list, net.always || [])) return true;
  return requester({
    title: 'Network access', danger: true, ok: 'Change it anyway', okTip: 'Save the list even though this browser loses access.',
    text: `This would lock out this computer (${net.callerIp}): it isn't in the new list, so it loses access to the drive straight away. ` +
          'To get back in, join the drive\'s setup network, or run "net allow reset" on its USB console.',
  });
}
// The generic form's list (if a page ever shows it) gets the same warning.
addSaveCheck('net.allow', list => lockoutOk(list));

// ---------------------------------------------------------------- Wi-Fi
const wifi = {
  skip: 'wifi.ssid,wifi.pass',
  build(box) {
    let last = {};
    box.innerHTML = `
      <section class="wifi-status"><h2>Status</h2><p class="st"></p>
        <div class="btn-row"><ard-button class="forget" danger hidden
          tip="Make the drive forget your Wi-Fi network. It goes back to its own setup network.">Forget network</ard-button></div></section>
      <section><h2>Join a network</h2><ard-wifi-join></ard-wifi-join></section>
      <h2 class="form-head">More Wi-Fi settings</h2>`;
    box.querySelector('.forget').addEventListener('click', async () => {
      const n = last;
      if (!await requester({ title: 'Forget network', danger: true, ok: 'Forget it', okTip: 'Forget the network and start the setup network.',
        text: `Forget ${n.ssid || 'the Wi-Fi network'}? The drive leaves it and starts its own setup network, ${n.ap?.ssid || 'RetroAmigaDrive'}. ` +
              'This page loses the drive unless this device is on the setup network.' })) return;
      try { toast((await post('/api/wifi/forget')).message); } catch (e) { toast(e.message, { level: 'error' }); }
    });
    return {
      show(page) {
        page.watch('net', n => {
          last = n || {};
          const st = box.querySelector('.st');
          if (!n) { st.textContent = '…'; return; }
          const host = n.host ? `http://${n.host}.local` : '';
          if (n.state === 'connected') {
            st.innerHTML = `Connected to <strong>${esc(n.ssid)}</strong> as ${esc(n.ip)}, signal ${esc(n.rssi)} dBm (channel ${esc(n.channel)}).
              ${host ? `Open the drive at <a href="${esc(host)}/" data-tip="The drive's name on your network. Some phones only know its address, ${esc(n.ip)}.">${esc(host)}</a>.` : ''}`;
          } else if (n.state === 'joining') {
            st.textContent = `Joining ${n.ssid}…`;
          } else {
            st.textContent = `Not on your Wi-Fi${n.ssid ? ` (saved: ${n.ssid})` : ''}. The drive's setup network ${n.ap?.ssid || ''} is on at 1.2.3.4.` +
              (n.lastError ? ` Last try: ${n.lastError}.` : '');
          }
          if (n.ap?.up && n.state === 'connected') st.insertAdjacentHTML('beforeend', ` The setup network ${esc(n.ap.ssid)} is on too.`);
          box.querySelector('.forget').hidden = !n.ssid;
        });
      },
    };
  },
};

// ---------------------------------------------------------------- Network access
const net = {
  skip: 'net.allow',
  build(box) {
    box.innerHTML = `
      <p class="me"></p>
      <h2>Allowed addresses</h2>
      <p class="muted">Computers and phones whose address is in one of these ranges can open this page. Phones joined to the drive's own setup network are always allowed.</p>
      <ul class="allow-list"></ul>
      <form class="allow-add btn-row">
        <input class="new-range" maxlength="18" placeholder="e.g. 192.168.1.0/24" autocomplete="off" spellcheck="false" aria-label="New range"
          data-tip="An address (192.168.1.23) or a range (192.168.1.0/24) to allow.">
        <ard-button type="submit" tip="Add this address or range to the list (saved when you choose Save).">Add</ard-button>
      </form>
      <p class="allow-error" role="alert" hidden></p>
      <p class="effect"></p>
      <div class="btn-row">
        <ard-button class="save" tip="Save the list. The drive uses it for new connections at once.">Save</ard-button>
        <ard-button class="revert" tip="Throw away the changes above and show the saved list again.">Undo changes</ard-button>
        <ard-button class="defaults" tip="Go back to the usual home-network ranges (10.x, 172.16–31.x and 192.168.x).">Restore defaults</ard-button>
      </div>
      <h2 class="form-head">More</h2>`;
    const $ = s => box.querySelector(s);
    let saved = [], list = [], info = { callerIp: '', always: [] }, def = [];
    const err = msg => { $('.allow-error').textContent = msg || ''; $('.allow-error').hidden = !msg; };
    const draw = () => {
      const me = info.callerIp;
      $('.me').innerHTML = `Your address: <strong>${esc(me)}</strong> ${allowedBy(me, saved, info.always) ? '✓ allowed' : '(allowed only through the setup network)'}`;
      $('.allow-list').innerHTML = list.map((r, i) => `<li><input value="${esc(r)}" data-i="${i}" maxlength="18" aria-label="Range ${i + 1}"
          data-tip="Change this range. Saved when you choose Save."> <span class="muted">${esc(describe(r))}${inRange(me, r) ? ' · includes this computer' : ''}</span>
          <ard-button class="rm" data-i="${i}" tip="Take this range off the list (saved when you choose Save).">Remove</ard-button></li>`).join('') +
        info.always.map(r => `<li><code>${esc(r)}</code> <span class="muted">${esc(describe(r))} · always allowed</span></li>`).join('');
      const changed = JSON.stringify(list) !== JSON.stringify(saved);
      const ok = allowedBy(me, list, info.always);
      $('.effect').innerHTML = !changed ? '' : ok
        ? 'After saving, this computer can still open the page.'
        : '<strong>After saving, this computer would be locked out.</strong>';
      $('.save').disabled = !changed;
      $('.save').setAttribute('why', 'Nothing has changed.');
      $('.revert').hidden = !changed;
    };
    const load = async () => {
      try {
        info = await get('/api/net');
        saved = [...(info.allow || [])];
        list = [...saved];
        const s = await loadSettings();
        def = s.settings.find(x => x.key === 'net.allow')?.default || [];
        err('');
        draw();
      } catch (e) { err(e.message); }
    };
    $('.allow-list').addEventListener('change', e => {
      const i = e.target.dataset.i;
      if (i === undefined || e.target.tagName !== 'INPUT') return;
      const v = e.target.value.trim();
      if (!parseRange(v)) { err(`'${v}' isn't an address or range (like 192.168.1.0/24).`); e.target.value = list[i]; return; }
      err('');
      list[i] = v;
      draw();
    });
    $('.allow-list').addEventListener('click', e => {
      const b = e.target.closest('.rm');
      if (!b) return;
      list.splice(Number(b.dataset.i), 1);
      draw();
    });
    $('.allow-add').addEventListener('submit', e => {
      e.preventDefault();
      const inp = $('.new-range'), v = inp.value.trim();
      if (!parseRange(v)) { err(`'${v}' isn't an address or range (like 192.168.1.0/24).`); return; }
      err('');
      list.push(v);
      inp.value = '';
      draw();
    });
    const save = async values => {
      if (!(await lockoutOk(values))) return;
      try {
        await patch('/api/settings', { 'net.allow': values });
        toast('Network access saved.');
        await load();
      } catch (e) {
        err(e.detail?.['net.allow'] || e.message);
      }
    };
    $('.save').addEventListener('click', () => save(list));
    $('.revert').addEventListener('click', () => { list = [...saved]; err(''); draw(); });
    $('.defaults').addEventListener('click', async () => {
      if (!await requester({ title: 'Restore defaults', ok: 'Restore', okTip: 'Put the default ranges back.',
        text: `Replace the list with the defaults (${def.join(', ')})?` })) return;
      save([...def]);
    });
    return { show(page) { load(); page.watch('rev.settings', () => { if (JSON.stringify(list) === JSON.stringify(saved)) load(); }, { now: false }); } };
  },
};

// ---------------------------------------------------------------- Sound, Drive, Time
const SOUND_TESTS = [
  ['spin', 'Spinning', 'Plays the disk spinning for 3 seconds, at the volume and loudness set below'],
  ['step', 'One step', 'Plays one click of the head moving to the next track'],
  ['seek', 'Long seek', 'Plays the head moving across 40 tracks, as when the computer jumps to another part of the disk'],
  ['swap', 'Disk swap', 'Plays a disk coming out, the pause, and the next disk going in'],
];
const sound = {
  build(box) {
    box.innerHTML = `
      <p class="snd-state note" hidden></p>
      <h2>Try it</h2>
      <div class="btn-row">${SOUND_TESTS.map(([w, label, tip]) =>
        `<ard-button class="snd-test" data-what="${w}" tip="${esc(tip)}">${esc(label)}</ard-button>`).join('')}</div>
      <h2 class="form-head">Settings</h2>`;
    box.querySelectorAll('.snd-test').forEach(b => b.addEventListener('click', async () => {
      try {
        const r = await post('/api/sound/test', { what: b.dataset.what });
        if (!r.audible) toast(r.message);
      } catch (e) { toast(e.message, { level: 'error' }); }
    }));
    return {
      show(page) {
        page.watch('sound', s => {
          if (!s) return;
          const p = box.querySelector('.snd-state');
          p.hidden = s.ok && s.audible;
          p.textContent = !s.ok ? "The sound hardware isn't answering, so the drive is silent. Check the amplifier's wiring."
            : 'The sound is muted or its volume is 0, so the drive is silent.';
        });
      },
    };
  },
};

const drive = {
  build(box, form) {
    const hook = () => {
      const f = form.field('drive.gapMs');
      if (!f || f.querySelector('.gap-warn')) return;
      const w = document.createElement('p');
      w.className = 'gap-warn note';
      w.textContent = 'Under 1000 ms the emulator can miss the change: FloppyBridge only checks for a new disk every half second.';
      f.querySelector('.field').append(w);
      const s = f.querySelector('ard-slider');
      const upd = () => { w.hidden = !(Number(s.value) < 1000); };
      s.addEventListener('input', upd);
      s.addEventListener('change', upd);
      upd();
      new MutationObserver(upd).observe(s, { attributes: true });
    };
    form.addEventListener('rendered', hook);
    hook();
    return { show() {} };
  },
};

const time = {
  build(box) {
    box.innerHTML = `<p class="clock"></p>`;
    let base = null;
    return {
      async show(page) {
        try {
          const i = await get('/api/info');
          base = i.timeValid ? Date.parse(i.time) - performance.now() : null;
        } catch { base = null; }
        page.watch('sys', s => {
          const c = box.querySelector('.clock');
          if (!s?.timeValid || base === null) {
            c.textContent = "The drive's clock isn't set yet. It sets itself from the internet once the drive is on your Wi-Fi.";
            return;
          }
          const n = page.store.get('net');
          c.innerHTML = `The drive's clock: <strong>${esc(new Date(base + performance.now()).toLocaleString())}</strong> (shown in this browser's time zone). ` +
            (n?.state === 'connected' ? 'Set from the internet.' : 'Set from a browser\'s clock (no internet on the setup network).');
        });
      },
    };
  },
};

// ---------------------------------------------------------------- Touch logo
const touch = {
  skip: 'touch.thresh,touch.calThresh,touch.quality',
  build(box) {
    box.innerHTML = `
      <p class="tl-status note" role="status">…</p>
      <div class="tl-meter"></div>
      <div class="btn-row"><ard-button class="tl-cal" tip="Measure the logo with and without your finger, so the drive knows what a touch looks like.">Calibrate…</ard-button></div>
      <section class="tl-sens">
        <h2>Sensitivity</h2>
        <p class="tl-ends muted"><span>More sensitive</span><span>Less sensitive</span></p>
        <ard-slider class="tl-level" label="Touch level compared with the calibrated one" min="50" max="150" step="5" unit="%" value="100"
          tip="How big a change counts as a touch, compared with what Calibrate chose. Lower is more sensitive."></ard-slider>
        <p class="tl-sens-note muted"></p>
        <div class="btn-row"><ard-button class="tl-back" tip="Go back to the touch level that Calibrate chose.">Back to calibrated value</ard-button></div>
      </section>
      <section>
        <h2>Test</h2>
        <ard-toggle class="tl-test" label="Try the logo (disks don't change)"
          tip="Touch the logo a few times, then put a floppy in and take it out as you normally would. Nothing should appear for the floppy."></ard-toggle>
        <p class="lamp-line" hidden><span class="lamp tl-flash"></span> <span class="tl-count" role="status"></span></p>
        <ul class="tl-events"></ul>
      </section>
      <h2 class="form-head">More</h2>`;
    const $ = sel => box.querySelector(sel);
    const meter = touchMeter($('.tl-meter'));
    const slider = $('.tl-level'), toggle = $('.tl-test');
    let cal = 0, thresh = 0, quality = 0, data = {};
    let mine = false;      // this panel turned test mode on
    let toggledAt = 0;     // when the user last flipped test mode: the drive's state lags a moment
    let seenAt = null;     // the last event already counted
    let times = [];        // when each touch of the test arrived

    const status = () => {
      let t;
      if (data.ok === false && !data.sim) t = 'Touch sensor not found.';
      else if (data.test) t = "Test mode: touches don't change disks.";
      else if (!data.thresh) t = 'Not calibrated yet: run Calibrate before the logo works.';
      else if (!quality) t = 'The touch level was set by hand.';
      else if (quality >= 8) t = 'Calibrated: signal Good.';
      else t = 'Calibrated: signal Weak (it may miss light touches).';
      if ($('.tl-status').textContent !== t) $('.tl-status').textContent = t;
    };
    const levelNote = () => { $('.tl-sens-note').textContent = `Touch level ${thresh} counts (calibrated: ${cal}).`; };
    const sensitivity = () => {
      $('.tl-sens').hidden = !cal;
      if (!cal) return;
      if (!slider.contains(document.activeElement)) slider.value = Math.min(150, Math.max(50, Math.round(thresh / cal * 20) * 5));
      levelNote();
      $('.tl-back').disabled = thresh === cal;
      $('.tl-back').setAttribute('why', "It's at the calibrated value already.");
    };
    const load = async () => {
      let s;
      try { s = await loadSettings(); } catch { return; }
      const v = k => Number(s.settings.find(x => x.key === k)?.value || 0);
      cal = v('touch.calThresh');
      thresh = v('touch.thresh');
      quality = v('touch.quality');
      sensitivity();
      status();
    };
    const level = async value => {
      try { await patch('/api/settings', { 'touch.thresh': value }); }
      catch (e) { toast(e.message, { level: 'error' }); }
    };
    const saveSoon = debounce(value => level(value), 500);
    const preview = () => Math.round(cal * Number(slider.value) / 100);
    slider.addEventListener('input', () => { if (cal) meter.preview(preview()); });
    slider.addEventListener('change', () => {
      if (!cal) return;
      thresh = preview();
      meter.preview(thresh);
      levelNote();
      saveSoon(thresh);
    });
    $('.tl-back').addEventListener('click', () => {
      saveSoon.cancel();
      slider.value = 100;
      thresh = cal;
      meter.preview(cal);
      level(cal);
    });
    $('.tl-cal').addEventListener('click', () => calibrateTouch());

    const testMode = async (on, opts) => {
      mine = on;
      try {
        await post('/api/touch/test', { on }, opts);
      } catch (e) {
        if (on) { mine = false; toggle.checked = false; toast(e.message, { level: 'error' }); }
      }
    };
    const count = () => {
      const now = Date.now();
      times = times.filter(t => now - t < 60000);
      $('.tl-count').textContent = data.test ? `${times.length} ${times.length === 1 ? 'touch' : 'touches'} in 1 min` : '';
      $('.tl-count').parentElement.hidden = !data.test;
    };
    toggle.addEventListener('change', () => {
      toggledAt = Date.now();
      if (toggle.checked) { times = []; $('.tl-events').innerHTML = ''; }
      testMode(toggle.checked);
    });
    const event = last => {
      if (!last || last.at === seenAt) return;
      seenAt = last.at;
      if (!data.test || !['tap', 'hold'].includes(last.kind)) return;
      times.push(Date.now());
      const li = document.createElement('li');
      li.textContent = `${last.kind === 'tap' ? 'Tap' : 'Hold'}  ${new Date().toLocaleTimeString()}`;
      $('.tl-events').prepend(li);
      while ($('.tl-events').children.length > 8) $('.tl-events').lastChild.remove();
      const lamp = $('.tl-flash');
      lamp.dataset.on = 'yes';
      setTimeout(() => delete lamp.dataset.on, 400);
    };
    const draw = d => {
      if (!d) return;
      const before = data.thresh;
      data = d;
      meter.show(d, cal);
      if (Date.now() - toggledAt > 1000) toggle.checked = !!d.test;
      if (seenAt === null) seenAt = d.last?.at ?? 0;  // what happened before this tab was opened
      else event(d.last);
      status();
      count();
      if (before !== undefined && before !== d.thresh) load();
    };
    const leaving = () => { if (mine) testMode(false, { keepalive: true }); };

    return {
      show(page) {
        seenAt = null;
        load();
        page.watch('touch', draw);
        page.watch('rev.settings', load, { now: false });
        page._offs.push(live('touch'));
        addEventListener('pagehide', leaving);
        // Leaving the tab or the page ends the test.
        page._offs.push(() => { removeEventListener('pagehide', leaving); leaving(); });
      },
    };
  },
};

// ---------------------------------------------------------------- Lights
const leds = {
  build(box) {
    box.innerHTML = `
      <p class="lamp-line"><span class="lamp red dl-lamp"></span> <span class="dl-word">…</span></p>
      <div class="btn-row"><ard-button class="dl-flash" tip="Flashes the red light three times so you can check it works and see how bright it is">Flash the drive light</ard-button></div>
      <h2 class="form-head">Settings</h2>`;
    box.querySelector('.dl-flash').addEventListener('click', async () => {
      try { await post('/api/leds/test'); }
      catch (e) { toast(e.message, { level: 'error' }); }
    });
    return {
      show(page) {
        page.watch('leds.front', f => {
          if (!f) return;
          const lamp = box.querySelector('.dl-lamp');
          if (f.on) lamp.dataset.on = 'yes';
          else delete lamp.dataset.on;
          box.querySelector('.dl-word').textContent = `The drive light is ${f.on ? 'on' : 'off'}.`;
        });
        page._offs.push(live('leds'));
      },
    };
  },
};

export const PANELS = { wifi, net, sound, drive, time, touch, leds };
