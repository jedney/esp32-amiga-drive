// app.js - the shell: loads the menu manifest (GET /api/ui), draws the drawer menu and the
// screen bar's status chips, starts the live connection, and shows pages as the path changes.
import './components/ard-window.js';
import './components/ard-button.js';
import './components/ard-cycle.js';
import './components/ard-toggle.js';
import './components/ard-slider.js';
import './components/ard-field.js';
import './components/ard-settings-form.js';
import './components/ard-table.js';
import './components/ard-gauge.js';
import './components/ard-progress.js';
import './components/ard-led.js';
import './components/ard-toast-stack.js';
import './components/ard-dropzone.js';
import './components/ard-empty.js';
import { get, patch, post } from './core/api.js';
import * as registry from './core/registry.js';
import * as router from './core/router.js';
import { store } from './core/store.js';
import * as tips from './core/tips.js';
import * as ws from './core/ws.js';
import { iconHref } from './core/theme.js';
import { offerWizard } from './core/wizard.js';
import { busy, debounce, esc, formatBytes, icon, requester, toast } from './core/ui.js';

const $ = s => document.querySelector(s);
let current = null;      // the page instance on screen
let currentUrl = null;

// ---------------------------------------------------------------- menu
function renderMenu() {
  const nav = $('#menu');
  nav.innerHTML = registry.allPages().map(p =>
    `<a class="menu-item" href="${router.href('/' + encodeURIComponent(p.id))}" data-id="${esc(p.id)}" data-tip="${esc(p.tip)}">${icon(p.icon || 'drawer')}<span>${esc(p.title)}</span></a>`).join('') +
    `<button type="button" class="menu-item more" data-tip="Show the rest of the menu.">${icon('more')}<span>More</span></button>`;
  nav.querySelector('.more').addEventListener('click', showMore);
  markCurrent(current?.id);
  updateChipTargets();
  drawDf0Icon(store.get('drive'));
}

// The DF0 icon on the desktop, as on Workbench: a disk captioned with its AmigaDOS volume name
// while one is in ("DF0:NDOS" for a disk that isn't AmigaDOS), the drive captioned "DF0:" when
// it's empty. The window keeps the title DF0:.
function drawDf0Icon(d) {
  const a = $('#menu .menu-item[data-id="drive"]');
  if (!a) return;
  const p = registry.page('drive');
  const inDrive = d?.present && !d.loading;
  const name = inDrive ? (d.volume || 'DF0:NDOS') : 'DF0:';
  a.querySelector('span').textContent = name;
  a.querySelector('use')?.setAttribute('href', iconHref(inDrive ? 'disk' : 'drive'));
  a.dataset.tip = `${p?.tip || ''}${inDrive ? ` It holds ${d.volume ? `the disk ${d.volume}` : "a disk that isn't AmigaDOS"}.` : d?.loading ? ' A disk is going in.' : ' It is empty.'}`;
}

function markCurrent(id) {
  for (const a of document.querySelectorAll('#menu .menu-item[data-id]')) {
    if (a.dataset.id === id) a.setAttribute('aria-current', 'page');
    else a.removeAttribute('aria-current');
  }
}

function showMore() {
  const p = requester({
    title: 'Menu', ok: 'Close', okTip: 'Close the menu.', cancel: null,
    html: `<div class="req-list">${registry.allPages().map(p =>
      `<a class="menu-item" href="${router.href('/' + encodeURIComponent(p.id))}" data-tip="${esc(p.tip)}">${icon(p.icon || 'drawer')}<span>${esc(p.title)}</span></a>`).join('')}</div>`,
  });
  const d = document.querySelector('dialog.requester:last-of-type');
  d?.querySelector('.req-list').addEventListener('click', e => { if (e.target.closest('a')) d.close(); });
  return p;
}

// ---------------------------------------------------------------- status chips
const CHIP_TARGETS = { df0: '/drive', usb: '/drive', sd: '/storage', rfid: '/rfid', wifi: '/settings/wifi', unsaved: '/drive' };

function renderChips() {
  $('#chips').innerHTML = `
    <button type="button" class="chip df0" data-chip="df0" data-tip="The disk in the drive."><ard-led></ard-led><span>DF0:</span><span class="t" data-tip="The disks of the collection in the drive.">…</span></button>
    <button type="button" class="chip sd" data-chip="sd" data-tip="The SD card." hidden><span class="t"></span></button>
    <button type="button" class="chip rfid" data-chip="rfid" data-tip="The tag reader." hidden><span class="t"></span></button>
    <button type="button" class="chip usb" data-chip="usb" data-tip="The drive's USB connection to the computer." hidden>${icon('plug', 'icon small')}</button>
    <button type="button" class="chip wifi" data-chip="wifi" data-tip="The drive's Wi-Fi."><span class="bars" data-n="0"><i></i><i></i><i></i><i></i></span><span class="t"></span></button>
    <button type="button" class="chip unsaved" data-chip="unsaved" hidden aria-label="Saving disk changes: don't switch off"
      data-tip="The drive is still saving changes the Amiga made to a disk. Don't switch it off or unplug it until this goes.">${icon('nopower', 'icon small')}</button>`;
  $('#chips').addEventListener('click', e => {
    const c = e.target.closest('.chip[data-href]');
    if (c) router.navigate(c.dataset.href);
  });
  store.watch('drive', drawDf0);
  store.watch('drive', drawDf0Icon);
  store.watch('drive.usb', drawUsb);
  store.watch('net', drawWifi);
  store.watch('sd', drawSd);
  store.watch('rfid', drawRfid);
}

function updateChipTargets() {
  for (const c of document.querySelectorAll('#chips .chip')) {
    let path = CHIP_TARGETS[c.dataset.chip];
    if (path === '/settings/wifi' && !registry.atLeast('setup')) path = null;  // no Wi-Fi tab at the Clean level
    if (path && registry.page(path.split('/')[1])) c.dataset.href = path;
    else delete c.dataset.href;
  }
}

function chipTip(c, text) {
  c.dataset.tip = text + (c.dataset.href ? ' Click to open its page.' : '');
}

const baseName = p => (p || '').replace(/^.*[/:]/, '').replace(/\.adf$/i, '');

// The title's own tip: the loaded collection's disks in order, ">" at the one in the drive (or
// the one going in next, during the eject gap).
function diskList(d) {
  const paths = d.disks || [];
  if (!d.set || !paths.length) return 'No collection is loaded.';
  const cur = d.disk || d.pending || 0;
  const lines = paths.map((p, i) => {
    let n = baseName(p);
    if (i + 1 === d.disk && d.volume && d.volume !== n) n += ` (${d.volume})`;
    return `${i + 1 === cur ? '>' : ' '} ${n}`;
  });
  return `${d.set}:\n${lines.join('\n')}`;
}

function drawDf0(d) {
  const c = $('#chips .df0'), t = c.querySelector('.t');
  if (!d) { t.textContent = '…'; return; }
  let name, tip;
  if (d.present && !d.loading) {
    name = d.volume || baseName(d.path) || `disk ${d.disk}`;
    tip = `DF0: holds ${name}${d.set ? `, disk ${d.disk} of ${d.count} of ${d.set}` : ''}${d.writeProtected ? ' (write-protected)' : ''}. The light shows what the drive is doing.`;
  } else if (d.loading) {
    name = 'loading…';
    tip = "DF0: a disk is being read into the drive's memory.";
  } else {
    name = 'empty';
    tip = d.pending ? `DF0: is empty for a moment; disk ${d.pending} goes in next.` : 'DF0: has no disk in it.';
  }
  t.textContent = name;
  t.dataset.tip = diskList(d);
  chipTip(c, tip);
  const u = $('#chips .unsaved');
  u.hidden = !(d.unsavedSectors > 0);
}

// The cable to the computer running the emulator (drive.usb {mounted, dtr, emulator}), as an icon:
// a USB plug while a computer is connected, a computer while an emulator uses the drive, nothing
// without a computer.
function drawUsb(u) {
  const c = $('#chips .usb');
  const state = !u ? 'none' : u.emulator ? 'emulator' : u.mounted ? 'pc' : 'none';
  c.dataset.state = state;
  c.hidden = state === 'none';
  if (state === 'none') return;
  c.querySelector('use').setAttribute('href', iconHref(state === 'emulator' ? 'computer' : 'plug'));
  chipTip(c, state === 'emulator'
    ? 'An emulator (WinUAE or Amiberry) is using the drive over USB.'
    : 'Connected to a computer over USB, but no emulator is using the drive. Start WinUAE or Amiberry with its floppy bridge set to Greaseweazle.');
  c.setAttribute('aria-label', c.dataset.tip);
}

function drawWifi(n) {
  const c = $('#chips .wifi'), bars = c.querySelector('.bars'), t = c.querySelector('.t');
  if (!n) { t.textContent = ''; bars.dataset.n = 0; return; }
  if (n.state === 'connected') {
    const r = n.rssi ?? -100;
    bars.dataset.n = r > -55 ? 4 : r > -67 ? 3 : r > -75 ? 2 : 1;
    t.textContent = '';
    chipTip(c, `On Wi-Fi network ${n.ssid}, signal ${r} dBm${n.ap?.up ? `, with the setup network ${n.ap.ssid} on too` : ''}.`);
  } else {
    bars.dataset.n = 0;
    t.textContent = n.state === 'joining' ? 'Joining…' : 'Setup';
    chipTip(c, n.state === 'joining' ? `Joining ${n.ssid || 'your Wi-Fi'}…`
      : `Not on your Wi-Fi: the drive runs its own setup network, ${n.ap?.ssid || 'RetroAmigaDrive'}.${n.lastError ? ` Last try: ${n.lastError}.` : ''}`);
  }
  c.setAttribute('aria-label', `Wi-Fi: ${c.dataset.tip}`);
}

function drawSd(s) {
  const c = $('#chips .sd');
  c.hidden = s === undefined;
  if (!s) return;
  const free = formatBytes((s.freeMB || 0) * 1048576);
  c.querySelector('.t').textContent = s.mounted ? `SD: ${free} free` : s.ejected ? 'SD: safe to remove'
    : s.present ? 'SD: unusable' : 'SD: none';
  chipTip(c, s.mounted ? `The SD card has ${free} free.`
    : s.ejected ? 'The SD card was safely removed: you can take it out.'
    : s.present ? `The SD card can't be used: ${s.error}` : 'There is no SD card in the drive.');
}

// The tag reader (rfid {enabled, reader, present}): shown once a reader has answered (or a
// simulated tag is on it), so a drive built without one shows nothing.
function drawRfid(r) {
  const c = $('#chips .rfid');
  c.hidden = !r || !(r.reader?.found || r.present);
  if (c.hidden) return;
  const p = r.present, m = p?.mapped;
  let text, tip;
  if (!r.enabled) { text = 'RFID: off'; tip = 'Reading tags is turned off (Settings, RFID tags).'; }
  else if (p) {
    text = m ? `RFID: ${m.collName}` : 'RFID: new tag';
    tip = m ? `The tag for ${m.collName}${m.of > 1 ? `, disk ${m.disk}` : ''} is on the reader.` : `A tag that isn't linked to a collection yet is on the reader (${p.uid}).`;
  } else if (!r.reader.ok) { text = 'RFID: no reader'; tip = 'The tag reader stopped answering. The drive keeps trying.'; }
  else { text = 'RFID: ready'; tip = 'The tag reader is waiting for a printed floppy.'; }
  c.querySelector('.t').textContent = text;
  chipTip(c, tip);
}

// ---------------------------------------------------------------- volume
// The speaker button in the screen bar and its popup (as the volume button by a Windows clock):
// a mute button, a slider and the level. It shows while the drive has working sound (the sound
// provider's ok), and saves sound.volume and sound.mute as settings.
let volDragUntil = 0;
const volIcon = (vol, muted) => muted || vol <= 0 ? 'speakermute' : vol <= 33 ? 'speaker0' : vol <= 66 ? 'speaker1' : 'speaker';

function renderVolume() {
  const btn = $('#volume'), pop = $('#volume-pop');
  pop.innerHTML = `<div class="vp-title">Volume</div>
    <div class="vp-row">
      <button type="button" class="vp-mute" aria-pressed="false" data-tip="Mute every drive sound, or bring them back.">${icon('speaker', 'icon')}</button>
      <input type="range" class="vp-range" min="0" max="100" step="1" aria-label="Volume" data-tip="How loud the drive sounds are. Drag, or use the arrow keys.">
      <span class="vp-pct" aria-hidden="true"></span>
    </div>`;
  btn.innerHTML = icon('speaker', 'icon small');
  const range = pop.querySelector('.vp-range'), mute = pop.querySelector('.vp-mute');
  const save = debounce(v => patch('/api/settings', { 'sound.volume': v }).catch(e => toast(e.message, { level: 'error' })), 250);
  range.addEventListener('input', () => {
    volDragUntil = Date.now() + 1500;
    const v = +range.value;
    drawVolumeLevel(v, false);
    save(v);
  });
  mute.addEventListener('click', async () => {
    const on = mute.getAttribute('aria-pressed') !== 'true';
    drawVolumeLevel(+range.value, on);
    try { await patch('/api/settings', { 'sound.mute': on }); } catch (e) { toast(e.message, { level: 'error' }); }
  });
  // Under the button, right-aligned to it, kept on screen.
  pop.addEventListener('beforetoggle', e => {
    if (e.newState !== 'open') return;
    const r = btn.getBoundingClientRect();
    pop.style.top = `${Math.round(r.bottom + 4)}px`;
    pop.style.right = `${Math.max(8, Math.round(innerWidth - r.right))}px`;
  });
  pop.addEventListener('toggle', e => btn.setAttribute('aria-expanded', String(e.newState === 'open')));
  store.watch('sound', drawVolume);
}

// The button's and the popup's look for a level (while the user drags, before the drive answers).
function drawVolumeLevel(vol, muted) {
  const pop = $('#volume-pop');
  const id = volIcon(vol, muted);
  $('#volume use')?.setAttribute('href', iconHref(id));
  pop.querySelector('.vp-mute use')?.setAttribute('href', iconHref(id));
  pop.querySelector('.vp-mute').setAttribute('aria-pressed', String(!!muted));
  pop.querySelector('.vp-mute').setAttribute('aria-label', muted ? 'Unmute' : 'Mute');
  pop.querySelector('.vp-pct').textContent = muted ? 'Muted' : `${vol}%`;
  pop.classList.toggle('muted-now', !!muted);
}

function drawVolume(s) {
  const btn = $('#volume');
  btn.hidden = !(s?.ok && typeof s.volume === 'number');
  if (btn.hidden) { $('#volume-pop').hidePopover?.(); return; }
  if (Date.now() < volDragUntil) return;  // the user is moving the slider: don't fight it
  $('#volume-pop .vp-range').value = s.volume;
  drawVolumeLevel(s.volume, s.muted);
  btn.dataset.tip = s.muted ? 'The drive sounds are muted. Click to change the volume or unmute them.'
    : `The drive's sound volume: ${s.volume}%. Click to change it or to mute the sounds.`;
}

// A tag the drive doesn't know: offer to link it (unless the RFID page is showing, which does).
function onRfidMessage(m) {
  if (!m.unknown || current?.id === 'rfid') return;
  toast(`A new tag is on the drive (${m.unknown}). Link it to a collection?`, {
    action: { label: 'Link it…', tip: 'Open the RFID Tags page to link this tag to a collection.',
      run: () => router.navigate(`/rfid/link/${encodeURIComponent(m.unknown)}`) },
  });
}

// ---------------------------------------------------------------- pages
function hideCurrent() {
  if (current) { try { current._hide(); } catch (e) { console.error(e); } }
  current = null;
}

function notFound(id) {
  hideCurrent();
  const home = registry.defaultPage();
  $('#page').innerHTML = `<ard-window title="Not found"><ard-empty icon="info" text="There is no page called ${esc(id)}."
    hint="It may belong to a feature this drive doesn't have." ${home ? `action="Go to ${esc(home.title)}" action-tip="Open the ${esc(home.title)} page."` : ''}></ard-empty></ard-window>`;
  $('#page ard-empty').addEventListener('action', () => router.navigate('/' + home.id));
  markCurrent(null);
  document.title = 'Retro Amiga Drive';
}

// A page the UI level (Settings > Appearance, on the drive) leaves out.
function levelHidden(p) {
  hideCurrent();
  const prefs = registry.page('settings');
  $('#page').innerHTML = `<ard-window title="${esc(p.title)}"><ard-empty icon="info" text="${esc(p.title)} is part of the ${esc(p.level === 'advanced' ? 'Advanced' : 'Setup')} level."
    hint="The drive shows only the day-to-day pages at its current UI level. Change the UI level under Settings, Appearance."
    ${prefs ? `action="Open Appearance" action-tip="Open the Appearance settings, where the UI level is chosen."` : ''}></ard-empty></ard-window>`;
  $('#page ard-empty').addEventListener('action', () => router.navigate('/settings/appearance'));
  markCurrent(null);
  document.title = 'Retro Amiga Drive';
}

// The Workbench desktop: no window, only the menu's icons (after the last window is closed).
function showDesktop() {
  hideCurrent();
  $('#page').replaceChildren();
  markCurrent(null);
  document.title = 'Retro Amiga Drive';
}

async function show(url) {
  currentUrl = url;
  const parts = url.pathname.split('/').filter(Boolean).map(decodeURIComponent);
  if (!parts.length) {
    // Opening the drive's address shows the default page; closing the last window leaves a
    // history entry marked as the desktop (router.closeToDesktop()), which stays the desktop on reload.
    const d = registry.defaultPage();
    if (d && !router.entryState().desktop) router.navigate('/' + d.id, { replace: true });
    else showDesktop();
    return;
  }
  const [id, ...rest] = parts;
  if (!registry.page(id)) {
    const hidden = registry.hiddenPage(id);
    if (hidden) levelHidden(hidden); else notFound(id);
    return;
  }
  let inst;
  try {
    inst = await busy(registry.instance(id));
  } catch (e) {
    console.error(e);
    hideCurrent();
    $('#page').innerHTML = `<ard-window title="${esc(registry.page(id).title)}"><ard-empty icon="info" text="This page couldn't be loaded."
      hint="${esc(e.message)}" action="Try again" action-tip="Load the page again."></ard-empty></ard-window>`;
    $('#page ard-empty').addEventListener('action', () => show(currentUrl));
    return;
  }
  if (currentUrl !== url) return;  // another navigation won meanwhile
  if (inst === current) {
    inst._hide();  // re-shown (a tab, or after a reconnect): its watches start again in onShow
  } else {
    hideCurrent();
    if (!inst.window) {
      const w = document.createElement('ard-window');
      w.setAttribute('title', inst.title);
      const root = document.createElement('div');
      root.className = 'page-root';
      w.append(root);
      $('#page').replaceChildren(w);
      inst.window = w;
      inst.root = root;
      inst.render(root);
    } else {
      $('#page').replaceChildren(inst.window);
    }
  }
  current = inst;
  markCurrent(id);
  document.title = `${inst.title} – Retro Amiga Drive`;
  const params = rest;
  params.query = url.searchParams;
  try {
    await inst.onShow(params);
  } catch (e) {
    console.error(e);
    toast(e.message || 'Something went wrong on this page.', { level: 'error' });
  }
}

async function refreshMenu() {
  try { await registry.loadManifest(); } catch { return; }
  renderMenu();
  document.documentElement.dataset.level = registry.level();
  const id = currentUrl?.pathname.split('/').filter(Boolean)[0];
  // A page that just appeared or went (a capability, or the UI level) is drawn again, as is
  // Settings, whose tabs follow the level.
  if (id && (!registry.page(id) || id === 'settings' || current?.levelAware)) show(currentUrl);
}

// ---------------------------------------------------------------- start
async function main() {
  tips.init();
  $('#help-toggle').addEventListener('click', () => { tips.helpMode.value = !tips.helpMode.value; });
  // Settings > Appearance can start touch screens in help mode.
  try { if (localStorage.getItem('ard.helpStart') === 'touch' && matchMedia('(pointer: coarse)').matches) tips.helpMode.value = true; } catch { /* private mode */ }
  renderChips();
  renderVolume();
  ws.start();

  // No clock on the setup network (no internet): give the drive this browser's, once.
  let timeSent = false;
  store.watch('sys.timeValid', v => {
    if (v === false && !timeSent) { timeSent = true; post('/api/time', { epochMs: Date.now() }).catch(() => {}); }
  });

  for (let wait = 1000; ; wait = Math.min(wait * 2, 5000)) {
    try { await registry.loadManifest(); break; } catch { await new Promise(r => setTimeout(r, wait)); }
  }
  renderMenu();
  document.documentElement.dataset.level = registry.level();

  let seenUiRev;
  store.watch('rev.ui', v => {
    if (v === undefined) return;
    if (seenUiRev !== undefined && v !== seenUiRev) refreshMenu();
    seenUiRev = v;
  });
  // Contact is back after the Guru band: the drive restarted or was switched off, often for a
  // firmware update that changes this page too, so load the whole page again.
  ws.on('reconnect', () => location.reload());
  ws.on('rfid', onRfidMessage);

  await router.start(show);
  offerWizard();  // first-time setup, on the setup network only
  unattendNotes();
}

// What unattend.ini on the SD card did at start-up (shown once), and a warning if a drive that is
// already set up found one (it may hold passwords). DESIGN §20.
async function unattendNotes() {
  let u;
  try { u = await get('/api/unattend'); } catch { return; }
  if (u.report) {
    const r = u.report;
    const more = r.ok ? '' : ` ${(r.errors || []).slice(0, 3).join(' ')}${(r.errors || []).length > 3 ? ' …' : ''}`;
    toast(`${r.message}${more}`, { level: r.ok ? 'info' : 'error', timeout: 0 });
  }
  if (u.ignored) {
    toast('An unattend.ini on the SD card was ignored: this drive is already set up. Delete it from the card: it may hold passwords.',
      { level: 'error' });
  }
}

main();
