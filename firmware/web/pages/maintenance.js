// Maintenance: backups (download or save on the SD card), restores, firmware updates from the
// browser, restart and factory reset. docs/web-api.md §12, docs/DESIGN.md "Backup and restore"
// and "Firmware updates".
import Page from './page.js';
import { on } from '../core/ws.js';
import { href } from '../core/router.js';
import { esc, formatBytes, requester, timeAgo, toast } from '../core/ui.js';

const PROJECT = 'esp32-amiga-drive';
const SECRET_WARNING = 'This backup will contain your Wi-Fi password and OpenAI key in plain text. Keep it somewhere safe.';
const PARTS = [
  { id: 'settings', label: 'Settings', tip: 'Everything under Settings: Wi-Fi network name, sound, drive behaviour, network access…', on: true },
  { id: 'secrets', label: 'Passwords and keys', tip: `The Wi-Fi password and the OpenAI key. ${SECRET_WARNING}`, on: false },
  { id: 'library', label: 'Disk list and collections', tip: 'Your library: every disk, collection and RFID tag, and the Trashcan.', on: true },
  { id: 'labels', label: 'Label pictures', tip: 'The label pictures of your collections, on the drive and on the SD card.', on: true },
  { id: 'images-internal', label: 'Disk images in drive memory', tip: 'The disk image files kept in the drive\'s own memory.', on: false },
  { id: 'images-sd', label: 'Disk images on the SD card', tip: 'The disk image files on the SD card. These can be large: saving the backup on the card is easier.', on: false },
];
const MODES = [
  { value: 'merge', label: 'Add to what\'s here', tip: 'Keep everything on this drive and add the backup\'s disks, collections and tags. Anything with the same name gets a new one, so nothing is lost.' },
  { value: 'replace', label: 'Replace everything here', tip: 'Make this drive what the backup says: its library, settings and files replace this drive\'s.' },
];
const SCOPES = [
  { value: 'settings', label: 'Settings only', tip: 'Every setting back to how it came: Wi-Fi, network access, sound, the OpenAI key… Disks and collections stay.' },
  { value: 'library', label: 'Settings and library', tip: 'The settings, and the list of disks, collections and tags. The disk image and label files stay, and are found again as disks without a collection.' },
  { value: 'everything', label: 'Everything', tip: 'The settings, the library and everything in the drive\'s own memory. The SD card stays as it is unless you tick the box below.' },
];

const sleep = ms => new Promise(r => setTimeout(r, ms));
const vparts = v => String(v || '').split(/[^0-9]+/).filter(Boolean).map(Number);
/** <0, 0, >0 as version a is older than, the same as, newer than b ("0.12" < "0.13"). */
export function compareVersions(a, b) {
  const x = vparts(a), y = vparts(b);
  for (let i = 0; i < Math.max(x.length, y.length); i++) if ((x[i] || 0) !== (y[i] || 0)) return (x[i] || 0) < (y[i] || 0) ? -1 : 1;
  return 0;
}

/** What a firmware .bin says about itself (esp_app_desc_t at byte 32), or {error}. */
export async function readFirmwareHeader(file) {
  const buf = new Uint8Array(await file.slice(0, 288).arrayBuffer());
  const notOurs = { error: 'This file isn\'t firmware for this drive. Use esp32-amiga-drive.bin from the firmware build.' };
  if (buf.length < 288 || buf[0] !== 0xE9) return notOurs;
  const dv = new DataView(buf.buffer);
  if (dv.getUint32(32, true) !== 0xABCD5432) return notOurs;
  const str = (off, n) => { const b = buf.subarray(off, off + n); const z = b.indexOf(0); return new TextDecoder().decode(z < 0 ? b : b.subarray(0, z)); };
  const d = { version: str(48, 32), project: str(80, 32), time: str(112, 16), date: str(128, 16), idf: str(144, 32) };
  if (d.project !== PROJECT) return notOurs;
  return d;
}

/** The first entry of a tar file, if it's manifest.json: the manifest, or {error}. */
export async function readManifest(file) {
  const head = new Uint8Array(await file.slice(0, 512).arrayBuffer());
  const bad = { error: 'This isn\'t a backup from the drive (it doesn\'t start with manifest.json).' };
  if (head.length < 512) return bad;
  const str = (off, n) => { const b = head.subarray(off, off + n); const z = b.indexOf(0); return new TextDecoder().decode(z < 0 ? b : b.subarray(0, z)); };
  let sum = 0;
  for (let i = 0; i < 512; i++) sum += i >= 148 && i < 156 ? 32 : head[i];
  if (parseInt(str(148, 8).trim(), 8) !== sum) return { error: 'This file is damaged or isn\'t a backup (its first header is wrong).' };
  if (str(0, 100) !== 'manifest.json') return bad;
  const size = parseInt(str(124, 12).trim(), 8);
  if (!(size > 0 && size <= 16384)) return bad;
  try {
    return JSON.parse(new TextDecoder().decode(await file.slice(512, 512 + size).arrayBuffer()));
  } catch {
    return bad;
  }
}

/** Waits for the drive to answer again after a restart: its /api/info, or null after `ms`. */
async function waitForDrive(api, { ms = 90000, until = () => true } = {}) {
  const end = Date.now() + ms;
  await sleep(3000);
  while (Date.now() < end) {
    try {
      const i = await api.get('/api/info', { timeout: 3000 });
      if (until(i)) return i;
    } catch { /* still restarting */ }
    await sleep(2000);
  }
  return null;
}

const describeManifest = m => {
  const c = m.counts || {};
  const when = m.created ? `${new Date(m.created).toLocaleString()} (${timeAgo(m.created)})` : 'an unknown time';
  const parts = (m.parts || []).map(p => PARTS.find(x => x.id === p)?.label || p).join(', ');
  return [
    ['From', `${esc(m.host || 'a drive')}${m.serial ? ` <span class="muted">(${esc(m.serial)})</span>` : ''}`],
    ['Made', esc(when)],
    ['Firmware', esc(m.fw || '?')],
    ['Holds', esc(parts || 'nothing')],
    ['Library', `${c.disks ?? 0} disks, ${c.collections ?? 0} collections, ${c.tags ?? 0} tags`],
    ['Files', `${c.labels ?? 0} labels, ${c.images ?? 0} disk images`],
  ].map(([k, v]) => `<dt>${esc(k)}</dt><dd>${v}</dd>`).join('');
};

export default class MaintenancePage extends Page {
  render(root) {
    root.innerHTML = `
      <div class="banner rolled-back" hidden role="alert"></div>
      <section class="m-backup"><h2>Backup</h2>
        <p class="muted">Choose what to keep. A backup is a .tar file: download it to this computer, or save it on the SD card.</p>
        <div class="maint-parts">${PARTS.map(p => `<div class="part-row">
            <ard-toggle class="p-${p.id}" label="${esc(p.label)}" tip="${esc(p.tip)}" ${p.on ? 'checked' : ''}></ard-toggle>
            <span class="muted size" data-size="${p.id}"></span></div>`).join('')}</div>
        <p class="secret-warning banner" hidden>${esc(SECRET_WARNING)}</p>
        <div class="btn-row">
          <ard-button class="download" icon="disk" tip="Make a backup of what's ticked and download it to this computer.">Download backup</ard-button>
          <ard-button class="to-sd" icon="sd" tip="Make a backup of what's ticked and save it on the SD card. Best for disk images: it can be gigabytes.">Save backup to SD card</ard-button>
          <ard-button class="cancel-sd" hidden tip="Stop saving the backup on the SD card. Nothing is kept.">Stop</ard-button>
        </div>
        <ard-progress class="sd-prog" label="Saving the backup on the SD card" hidden></ard-progress>
        <h3>Backups on the SD card</h3>
        <div class="sd-list"><p class="muted">Loading…</p></div>
      </section>
      <section class="m-restore"><h2>Restore</h2>
        <p class="muted">Put a backup back: drop its .tar file here, or choose one saved on the SD card above.</p>
        <ard-dropzone class="r-drop" single accept=".tar" icon="drawer" label="Drop a backup (.tar) here, or click to choose one"
          tip="Choose a backup file made by this drive (or another one). Nothing changes until you confirm."></ard-dropzone>
        <div class="r-plan" hidden>
          <dl class="facts r-facts"></dl>
          <ard-cycle class="r-mode" label="How" tip="Add the backup to what's on this drive, or replace this drive's library, settings and files with it."></ard-cycle>
          <div class="maint-parts r-parts"></div>
          <div class="btn-row">
            <ard-button class="r-go" danger tip="Restore the backup. The drive ejects the disk, restores, and restarts.">Restore</ard-button>
            <ard-button class="r-cancel" tip="Forget this backup and change nothing.">Cancel</ard-button>
          </div>
        </div>
        <ard-progress class="r-prog" label="Sending the backup" hidden></ard-progress>
        <div class="r-report" hidden></div>
      </section>
      <section class="m-update"><h2>Firmware update</h2>
        <dl class="facts fw-facts"><dd class="muted">Loading…</dd></dl>
        <p class="muted">The update file is <code>firmware/build/esp32-amiga-drive.bin</code> after <code>idf.py build</code>.
          The drive writes it to its spare firmware slot, restarts, and checks itself for 30 seconds; if the new firmware
          doesn't start properly it goes back to this one by itself. Updates don't change the software catalogue or how the
          drive's memory is divided: those are flashed over USB.</p>
        <ard-dropzone class="u-drop" single accept=".bin" icon="file" label="Drop a firmware file (.bin) here, or click to choose one"
          tip="Choose the firmware file to install. The drive checks it's firmware for this drive before anything changes."></ard-dropzone>
        <div class="u-plan" hidden>
          <p class="u-text"></p>
          <div class="btn-row">
            <ard-button class="u-go" tip="Install this firmware. The drive restarts when it's written.">Update</ard-button>
            <ard-button class="u-cancel" tip="Forget this file and change nothing.">Cancel</ard-button>
          </div>
        </div>
        <ard-progress class="u-prog" label="Sending the firmware" hidden></ard-progress>
        <div class="btn-row">
          <ard-button class="u-back" hidden danger tip="Start the firmware in the other slot instead: the version this drive ran before.">Go back to the other firmware</ard-button>
        </div>
      </section>
      <section class="m-unattend"><h2>Set up another drive</h2>
        <p class="muted">A setup file (unattend.ini) holds this drive's settings. A drive that hasn't been set up yet
          reads it from its SD card when it starts, applies the settings, formats the card and restarts.</p>
        <div class="btn-row">
          <ard-button class="unattend" icon="file" tip="Download this drive's settings as unattend.ini, with {PASSWORD} where its passwords and keys go. You fill those in and copy the file to a fresh SD card.">Make a setup file (unattend.ini)</ard-button>
        </div>
      </section>
      <section class="m-system"><h2>Restart and reset</h2>
        <div class="btn-row">
          <ard-button class="restart" tip="Restart the drive. Disk changes are saved first; the emulator loses the drive for about 10 seconds.">Restart</ard-button>
        </div>
        <h3>Factory reset</h3>
        <p class="muted">Put the drive back to how it came. Make a backup first: this can't be undone.
          The software catalogue is never erased.</p>
        <ard-cycle class="f-scope" label="Erase" tip="How much to erase."></ard-cycle>
        <ard-toggle class="f-sd" label="Also delete the drive's folder on the SD card" tip="With Everything: also delete the drive's folder on the SD card (disk images, labels and backups there). Other files on the card stay."></ard-toggle>
        <div class="btn-row">
          <ard-button class="f-go" danger tip="Erase what's chosen above and restart the drive. You type RESET to confirm.">Factory reset…</ard-button>
        </div>
        <p><a href="${href('/about')}" data-tip="Version, health and licences.">About this drive</a></p>
      </section>`;
    this.root = root;
    const $ = s => root.querySelector(s);
    this.$ = $;
    $('.r-mode').options = MODES;
    $('.r-mode').value = 'merge';
    $('.f-scope').options = SCOPES;
    $('.f-scope').value = 'settings';
    $('.p-secrets').addEventListener('change', () => this.drawSecretWarning());
    $('.download').addEventListener('click', () => this.download());
    $('.to-sd').addEventListener('click', () => this.toSd());
    $('.cancel-sd').addEventListener('click', () => this.api.post('/api/backup/cancel').catch(e => toast(e.message, { level: 'error' })));
    $('.r-drop').addEventListener('files', e => this.pickBackup(e.detail.files[0]?.file));
    $('.r-cancel').addEventListener('click', () => this.clearRestore());
    $('.r-go').addEventListener('click', () => this.restore());
    $('.u-drop').addEventListener('files', e => this.pickFirmware(e.detail.files[0]?.file));
    $('.u-cancel').addEventListener('click', () => this.clearFirmware());
    $('.u-go').addEventListener('click', () => this.update());
    $('.u-back').addEventListener('click', () => this.goBack());
    $('.restart').addEventListener('click', () => this.restart());
    $('.unattend').addEventListener('click', () => this.unattend());
    $('.f-go').addEventListener('click', () => this.factoryReset());
    $('.sd-list').addEventListener('click', e => {
      const b = e.target.closest('[data-act]');
      if (!b) return;
      const name = b.closest('[data-name]')?.dataset.name;
      if (b.dataset.act === 'download') this.fetchFile(`/api/backup/sd/${encodeURIComponent(name)}`);
      if (b.dataset.act === 'restore') this.pickSdBackup(name);
      if (b.dataset.act === 'delete') this.deleteSd(name);
    });
  }

  onShow() {
    this._offs.push(on('job', m => this.onJob(m)));
    this.loadEstimate();
    this.loadList();
    this.loadFirmware();
    this.loadReport();
    this.watch('sd.mounted', () => this.loadList(), { now: false });
  }

  // ------------------------------------------------------------ the unsaved-changes guard
  async saving() {
    if ((this.store.get('drive')?.unsavedSectors || 0) > 0) toast('Saving the Amiga\'s changes…');
  }

  // ------------------------------------------------------------ backup
  chosen() {
    return PARTS.filter(p => this.$(`.p-${p.id}`).checked).map(p => p.id);
  }

  drawSecretWarning() {
    this.$('.secret-warning').hidden = !this.$('.p-secrets').checked;
  }

  async loadEstimate() {
    try {
      const e = await this.api.get('/api/backup/estimate');
      for (const p of PARTS) {
        const el = this.root.querySelector(`[data-size="${p.id}"]`);
        if (p.id === 'secrets') { el.textContent = ''; continue; }
        const files = e.files?.[p.id];
        el.textContent = `${formatBytes(e.bytes[p.id] || 0)}${files != null ? `, ${files} ${files === 1 ? 'file' : 'files'}` : ''}` +
          (p.id === 'images-sd' && !e.sdIn ? ' (the SD card isn\'t in)' : '');
      }
    } catch (err) {
      toast(err.message, { level: 'error' });
    }
  }

  async download() {
    const parts = this.chosen();
    if (!parts.length) return toast('Tick at least one thing to back up.', { level: 'error' });
    if (parts.includes('secrets') && !await requester({ title: 'Passwords in the backup', ok: 'Download', okTip: 'Make the backup with the passwords and keys in it.',
      text: SECRET_WARNING })) return;
    await this.saving();
    this.fetchFile(`/api/backup?parts=${encodeURIComponent(parts.join(','))}&now=${Date.now()}`);
    toast('The backup is downloading. Your browser shows its progress.');
  }

  // A download the browser saves itself (it shows the progress), however big.
  fetchFile(url) {
    const a = document.createElement('a');  // tip-ok: never shown, only clicked
    a.href = url;
    a.download = '';
    document.body.append(a);
    a.click();
    a.remove();
  }

  async toSd() {
    const parts = this.chosen();
    if (!parts.length) return toast('Tick at least one thing to back up.', { level: 'error' });
    if (parts.includes('secrets') && !await requester({ title: 'Passwords in the backup', ok: 'Save', okTip: 'Make the backup with the passwords and keys in it.',
      text: SECRET_WARNING })) return;
    await this.saving();
    const b = this.$('.to-sd');
    b.busy = true;
    try {
      const r = await this.api.post('/api/backup/to-sd', { parts: parts.join(','), now: Date.now() }, { timeout: 40000 });
      this.$('.sd-prog').hidden = false;
      this.$('.sd-prog').label = r.message;
      this.$('.cancel-sd').hidden = false;
    } catch (e) {
      toast(e.message, { level: 'error' });
      b.busy = false;
    }
  }

  onJob(m) {
    if (m.kind === 'backup') {
      const p = this.$('.sd-prog');
      p.hidden = false;
      if (m.state === 'running') return p.update(m.done, m.total);
      this.$('.to-sd').busy = false;
      this.$('.cancel-sd').hidden = true;
      p.done(m.state === 'done' ? 'Saved' : 'Not saved');
      toast(m.msg, { level: m.state === 'done' ? 'info' : 'error' });
      this.loadList();
    } else if (m.kind === 'restore' && this.restoring && m.state === 'running' && m.total) {
      // Restoring from the SD card: the drive reports how far it has read.
      if (this.fromSd) this.$('.r-prog').update(m.done, m.total);
    } else if (m.kind === 'update' && m.state === 'running' && this.updating) {
      this.$('.u-prog').label = 'Writing the firmware';
    }
  }

  async loadList() {
    const box = this.$('.sd-list');
    let r;
    try {
      r = await this.api.get('/api/backup/list');
    } catch (e) {
      box.innerHTML = `<p>${esc(e.message)}</p>`;
      return;
    }
    this.sdBackups = r.backups || [];
    if (!r.sd) { box.innerHTML = `<p class="muted">${esc(r.message || 'The SD card isn\'t in.')}</p>`; return; }
    if (!this.sdBackups.length) { box.innerHTML = '<p class="muted">None yet.</p>'; return; }
    box.innerHTML = `<ul class="backup-list">${this.sdBackups.map(b => {
      const m = b.manifest || {};
      const what = m.created ? `${new Date(m.created).toLocaleString()}` : '';
      return `<li data-name="${esc(b.name)}"><div><strong>${esc(b.name)}</strong>
          <span class="muted">${esc(formatBytes(b.bytes))}${what ? `, ${esc(what)}` : ''}${m.fw ? `, firmware ${esc(m.fw)}` : ''}</span></div>
        <div class="btn-row">
          <ard-button data-act="download" icon="file" tip="Download this backup from the SD card to this computer.">Download</ard-button>
          <ard-button data-act="restore" tip="Restore this backup onto the drive. You choose how before anything changes.">Restore…</ard-button>
          <ard-button data-act="delete" danger tip="Delete this backup from the SD card.">Delete</ard-button>
        </div></li>`;
    }).join('')}</ul>`;
  }

  async deleteSd(name) {
    if (!await requester({ title: 'Delete backup', danger: true, ok: 'Delete', okTip: 'Delete the backup file from the SD card.',
      text: `Delete ${name} from the SD card? It can't be brought back.` })) return;
    try {
      toast((await this.api.del(`/api/backup/sd/${encodeURIComponent(name)}`)).message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    }
    this.loadList();
  }

  // ------------------------------------------------------------ restore
  clearRestore() {
    this.backupFile = null;
    this.fromSd = null;
    this.$('.r-plan').hidden = true;
  }

  async pickBackup(file) {
    if (!file) return;
    const m = await readManifest(file);
    if (m.error) return toast(m.error, { level: 'error' });
    this.backupFile = file;
    this.fromSd = null;
    this.showPlan(m, `${file.name}, ${formatBytes(file.size)}`);
  }

  pickSdBackup(name) {
    const b = (this.sdBackups || []).find(x => x.name === name);
    if (!b?.manifest) return toast('This backup\'s contents can\'t be read.', { level: 'error' });
    this.backupFile = null;
    this.fromSd = name;
    this.showPlan(b.manifest, `${name} on the SD card, ${formatBytes(b.bytes)}`);
    this.$('.m-restore').scrollIntoView({ behavior: 'smooth' });
  }

  showPlan(m, source) {
    if (m.format > 1) return toast('This backup was made by newer firmware. Update this drive\'s firmware first.', { level: 'error' });
    this.manifest = m;
    this.$('.r-facts').innerHTML = `<dt>File</dt><dd>${esc(source)}</dd>` + describeManifest(m);
    const parts = PARTS.filter(p => (m.parts || []).includes(p.id));
    this.$('.r-parts').innerHTML = parts.map(p => `<div class="part-row"><ard-toggle class="rp-${p.id}" checked label="${esc(p.label)}"
        tip="Restore this part of the backup. Untick it to leave this drive's own as it is."></ard-toggle></div>`).join('');
    this.$('.r-plan').hidden = false;
    this.$('.r-report').hidden = true;
  }

  async restore() {
    const m = this.manifest;
    const parts = PARTS.filter(p => this.root.querySelector(`.rp-${p.id}`)?.checked).map(p => p.id);
    if (!parts.length) return toast('Tick at least one part to restore.', { level: 'error' });
    const mode = this.$('.r-mode').value;
    const how = mode === 'merge' ? 'add the backup to what\'s on this drive' : 'replace this drive\'s library, settings and files with the backup\'s';
    if (!await requester({ title: 'Restore', danger: mode === 'replace', ok: 'Restore', okTip: 'Restore the backup now.',
      text: `The drive will eject the disk, ${how}, and restart. ${m?.host ? `The backup is from ${m.host}.` : ''}` })) return;
    await this.saving();
    const prog = this.$('.r-prog');
    prog.hidden = false;
    prog.label = this.fromSd ? 'Restoring from the SD card' : 'Sending the backup';
    this.$('.r-go').busy = true;
    this.restoring = true;
    const q = `mode=${mode}&parts=${encodeURIComponent(parts.join(','))}`;
    let r;
    try {
      r = this.fromSd
        ? await this.api.post('/api/restore/from-sd', { name: this.fromSd, mode, parts: parts.join(',') }, { timeout: 3600000 })
        : await this.api.upload(`/api/restore?${q}`, this.backupFile, { contentType: 'application/x-tar', onProgress: (d, t) => {
          prog.update(d, t);
          if (d >= t) prog.label = 'Restoring: writing the files';
        } });
    } catch (e) {
      this.restoring = false;
      this.$('.r-go').busy = false;
      prog.hidden = true;
      this.showReport(e.detail, e.message);
      return toast(e.message, { level: 'error' });
    }
    prog.done('Restored');
    this.clearRestore();
    this.$('.r-go').busy = false;
    toast(`${r.message || 'Restored.'} Waiting for the drive to restart…`);
    this.showReport(r, r.message);
    const i = await waitForDrive(this.api);
    this.restoring = false;
    toast(i ? 'The drive has restarted.' : 'The drive hasn\'t answered yet. Reload this page in a moment.', { level: i ? 'info' : 'error' });
    if (i) this.loadReport();
  }

  // A report: the reply to a restore, or the one the drive kept until after its restart.
  showReport(rep, message) {
    const box = this.$('.r-report');
    if (!rep) { box.hidden = true; return; }
    const a = rep.applied || {};
    const list = (title, items) => items?.length
      ? `<h3>${esc(title)}</h3><ul>${items.slice(0, 50).map(x => `<li>${esc(typeof x === 'string' ? x : `${x.path ? `${x.path}: ` : ''}${x.reason}`)}</li>`).join('')}${items.length > 50 ? `<li>…and ${items.length - 50} more</li>` : ''}</ul>`
      : '';
    box.innerHTML = `<h3>${rep.ok === false ? 'Not restored' : 'Restored'}</h3>
      <p>${esc(message || rep.message || '')}</p>
      ${rep.ok === false ? '' : `<dl class="facts"><dt>Disks</dt><dd>${a.disks ?? 0}</dd><dt>Collections</dt><dd>${a.collections ?? 0}</dd>
        <dt>Tags</dt><dd>${a.tags ?? 0}</dd><dt>Labels</dt><dd>${a.labels ?? 0}</dd><dt>Disk images</dt><dd>${a.images ?? 0}</dd>
        <dt>Settings</dt><dd>${a.settings ?? 0}</dd></dl>`}
      ${list('Warnings', rep.warnings)}${list('Given new ids', rep.remapped)}${list('Renamed', rep.renamed)}${list('Left out', rep.skipped)}`;
    box.hidden = false;
  }

  async loadReport() {
    try {
      const r = await this.api.get('/api/restore/report');
      if (r.report) this.showReport(r.report, r.report.message);
    } catch { /* nothing to show */ }
  }

  // ------------------------------------------------------------ firmware
  async loadFirmware() {
    const facts = this.$('.fw-facts');
    let o;
    try {
      o = await this.api.get('/api/ota');
    } catch (e) {
      facts.innerHTML = `<dd>${esc(e.message)}</dd>`;
      return;
    }
    this.ota = o;
    const state = { checking: 'checking itself (30 seconds after starting)', confirmed: 'confirmed after an update', flashed: 'installed over USB', new: 'new' }[o.state] || o.state;
    facts.innerHTML = `<dt>Running</dt><dd>${esc(o.version)} <span class="muted">(slot ${esc(o.running)}, ${esc(state)})</span></dd>
      <dt>Other slot</dt><dd>${o.other?.valid ? `${esc(o.other.version)} <span class="muted">(slot ${esc(o.other.slot)})</span>` : `empty <span class="muted">(slot ${esc(o.other?.slot)})</span>`}</dd>
      ${o.check && o.check !== 'passed' ? `<dt>Self-check</dt><dd>${esc(o.check)}</dd>` : ''}`;
    const back = this.$('.u-back');
    back.hidden = !o.other?.valid;
    const banner = this.$('.rolled-back');
    if (o.rolledBack) {
      banner.innerHTML = `<span>The last update (${esc(o.rolledBack.version)}) didn't start properly, so the drive went back to version ${esc(o.version)}.</span>
        <ard-button class="dismiss" tip="Hide this message.">OK</ard-button>`;
      banner.querySelector('.dismiss').addEventListener('click', async () => {
        try { await this.api.post('/api/ota/dismiss'); } catch { /* shown again next time */ }
        banner.hidden = true;
      });
      banner.hidden = false;
    } else {
      banner.hidden = true;
    }
  }

  clearFirmware() {
    this.fwFile = null;
    this.$('.u-plan').hidden = true;
  }

  async pickFirmware(file) {
    if (!file) return;
    const d = await readFirmwareHeader(file);
    if (d.error) {
      this.clearFirmware();
      return toast(d.error, { level: 'error' });
    }
    this.fwFile = file;
    this.fwDesc = d;
    const cur = this.ota?.version || '?';
    const cmp = compareVersions(d.version, cur);
    const built = d.date ? ` (built ${d.date}${d.time ? ` ${d.time}` : ''})` : '';
    this.$('.u-text').innerHTML = cmp === 0
      ? `This is the version the drive runs already: <strong>${esc(d.version)}</strong>${esc(built)}. Install it again?`
      : `Update from <strong>${esc(cur)}</strong> to <strong>${esc(d.version)}</strong>${esc(built)}?` +
        (cmp < 0 ? ' <span class="muted">This is an older version.</span>' : '');
    this.$('.u-plan').hidden = false;
  }

  async update(force = false, allowDowngrade = false) {
    const d = this.fwDesc, cur = this.ota?.version || '';
    if (!allowDowngrade && compareVersions(d.version, cur) < 0) {
      if (!await requester({ title: 'Older firmware', danger: true, ok: 'Go back', okTip: 'Install the older firmware anyway.',
        text: `${d.version} is older than the drive's ${cur}. Older firmware may not read a library or settings saved by newer firmware. Install it anyway?` })) return;
      allowDowngrade = true;
    }
    await this.saving();
    const prog = this.$('.u-prog');
    prog.hidden = false;
    prog.label = 'Sending the firmware';
    this.$('.u-go').busy = true;
    this.updating = true;
    const q = [force ? 'force=1' : '', allowDowngrade ? 'allowDowngrade=1' : ''].filter(Boolean).join('&');
    try {
      await this.api.upload(`/api/ota${q ? `?${q}` : ''}`, this.fwFile, { onProgress: (s, t) => {
        prog.update(s, t);
        if (s >= t) prog.label = 'Writing the firmware';
      } });
    } catch (e) {
      this.updating = false;
      this.$('.u-go').busy = false;
      prog.hidden = true;
      if (e.code === 'emulator' && await requester({ title: 'Emulator running', danger: true, ok: 'Update anyway', okTip: 'Update now: the emulator loses the drive while it restarts.',
        text: 'An emulator is using the drive. It loses the drive while the drive restarts, and may give up on it. Close the emulator first, or update anyway?' }))
        return this.update(true, allowDowngrade);
      return toast(e.message, { level: 'error' });
    }
    prog.done('Restarting…');
    toast(`Firmware ${d.version} is written. The drive is restarting…`);
    const i = await waitForDrive(this.api, { until: x => x.fw === d.version || x.uptimeS < 60, ms: 60000 });
    this.updating = false;
    this.$('.u-go').busy = false;
    this.clearFirmware();
    if (!i) return toast('The drive hasn\'t answered for a minute. Check it, then reload this page.', { level: 'error' });
    if (i.fw !== d.version) toast(`The drive restarted with ${i.fw}: the update didn't start properly, so it went back.`, { level: 'error' });
    else toast(`The drive runs ${i.fw} now. It confirms the update after 30 seconds.`);
    setTimeout(() => location.reload(), 1500);
  }

  async goBack() {
    const o = this.ota;
    if (!await requester({ title: 'Other firmware', danger: true, ok: 'Restart into it', okTip: 'Restart the drive into the other slot\'s firmware.',
      text: `Restart the drive into the other slot's firmware (${o?.other?.version})? It replaces ${o?.version} until you update again.` })) return;
    await this.saving();
    try {
      toast((await this.api.post('/api/ota/rollback', {}, { timeout: 40000 })).message);
    } catch (e) {
      return toast(e.message, { level: 'error' });
    }
    const i = await waitForDrive(this.api, { until: x => x.fw === o?.other?.version, ms: 60000 });
    toast(i ? `The drive runs ${i.fw} now.` : 'The drive hasn\'t answered yet. Reload this page in a moment.', { level: i ? 'info' : 'error' });
    if (i) setTimeout(() => location.reload(), 1500);
  }

  // ------------------------------------------------------------ unattend.ini
  async unattend() {
    this.fetchFile('/api/settings/unattend.ini');
    await requester({
      title: 'Setup file', ok: 'OK', okTip: 'Close this.', cancel: null,
      html: `<p>unattend.ini is downloading. To set up another drive with it:</p>
        <ol>
          <li>Open it in a text editor (Notepad, TextEdit…) and replace every <code>{PASSWORD}</code> at the top with the
            real password or key. Change any other setting you like: lines starting with # are left at their defaults.</li>
          <li>Save it as <strong>unattend.ini</strong> in the root folder of a <strong>freshly formatted FAT32</strong> SD card.</li>
          <li>Put the card in a drive that hasn't been set up (a new one, or one after Factory reset → Settings only) and
            switch it on. It applies the settings and restarts by itself.</li>
        </ol>
        <p><strong>Warning: after the setup runs, the drive formats the SD card. Everything on the card is erased</strong>,
          the file and its passwords too. Use a blank card.</p>
        <p class="muted">If something in the file is wrong, the drive changes nothing and writes what's wrong to
          unattend.log on the card. The same instructions are at the top of the file.</p>`,
    });
  }

  // ------------------------------------------------------------ restart and reset
  async restart() {
    if (!await requester({ title: 'Restart', ok: 'Restart', okTip: 'Restart the drive now.',
      text: 'Restart the drive now? Disk changes are saved first. The emulator loses the drive for about 10 seconds, and this page reconnects by itself.' })) return;
    await this.saving();
    const b = this.$('.restart');
    b.busy = true;
    try {
      toast((await this.api.post('/api/system/restart', {}, { timeout: 40000 })).message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async factoryReset() {
    const scope = this.$('.f-scope').value;
    const sd = scope === 'everything' && this.$('.f-sd').checked;
    const what = {
      settings: 'Every setting goes back to how it came, including the Wi-Fi network: the drive starts its setup network (RetroAmigaDrive) afterwards.',
      library: 'Every setting, and your library of disks, collections and tags. Disk image and label files stay and are found again as disks without a collection. The drive starts its setup network afterwards.',
      everything: `Every setting, your library, and everything in the drive's own memory (the test disks come back). ${sd ? 'The drive\'s folder on the SD card is deleted too.' : 'The SD card stays as it is.'} The drive starts its setup network afterwards.`,
    }[scope];
    if (!await requester({ title: 'Factory reset', danger: true, ok: 'Erase and restart', okTip: 'Erase what\'s described and restart the drive.',
      cancelTip: 'Keep everything as it is.', confirmText: 'RESET', text: `${what} This can't be undone.` })) return;
    await this.saving();
    const b = this.$('.f-go');
    b.busy = true;
    try {
      toast((await this.api.post('/api/system/factory-reset', { confirm: 'RESET', scope, eraseSd: sd }, { timeout: 120000 })).message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }
}
