// Storage: the drive's own memory and the SD card (space, the card's state, Safely remove,
// Format, speed test), where new files go, moving disk images between the two, changes waiting
// for an SD card that was taken out, and a file browser for both. docs/web-api.md §9.
// At the Clean UI level only the space and state show (and the changes waiting for a card):
// the rest is marked setup-only (css/base.css).
import Page from './page.js';
import { on } from '../core/ws.js';
import { href } from '../core/router.js';
import { atLeast } from '../core/registry.js';
import { esc, formatBytes, icon, requester, timeAgo, toast } from '../core/ui.js';

const MB = 1048576;
const WHERE = [
  { value: 'auto', label: 'Automatic', tip: 'The SD card when it\'s in, otherwise the drive\'s own memory.' },
  { value: 'internal', label: 'Drive memory', tip: 'Always the drive\'s own memory.' },
  { value: 'sd', label: 'SD card', tip: 'Always the SD card. Saving fails while it\'s out.' },
];
const VOLS = [
  { value: 'internal', label: 'Drive memory', tip: 'Show the files in the drive\'s own memory.' },
  { value: 'sd', label: 'SD card', tip: 'Show the files on the SD card.' },
];
const volName = v => (v === 'sd' ? 'the SD card' : 'the drive\'s memory');

export default class StoragePage extends Page {
  render(root) {
    root.innerHTML = `
      <div class="banner orphans" hidden role="alert"></div>
      <div class="volumes">
        <section class="vol vol-internal" data-tip="The drive's own memory: the library, settings, and any disk images kept there.">
          <h2>${icon('drive')} Drive memory</h2>
          <ard-gauge class="g-int" tip="How full the drive's own memory is."></ard-gauge>
          <p class="muted int-text"></p>
        </section>
        <section class="vol vol-sd" data-tip="The microSD card in the drive: disk images and label pictures can live here.">
          <h2>${icon('sd')} SD card</h2>
          <div class="sd-body"></div>
          <div class="btn-row sd-actions setup-only">
            <ard-button class="eject" icon="sd" tip="Save everything on the card, then stop using it, so you can take it out safely.">Safely remove card</ard-button>
            <ard-button class="mount" hidden tip="Use the card again without taking it out.">Use the card again</ard-button>
            <ard-button class="format" danger tip="Erase the card and format it as FAT32 for the drive.">Format card</ard-button>
            <ard-button class="speed" tip="Write and read 4 MB on the card and show how fast it is.">Speed test</ard-button>
          </div>
        </section>
      </div>
      <section class="setup-only">
        <h2>Where new files go</h2>
        <ard-field label="Disk images" tip="Where new disk images are saved. Auto uses the SD card when it's in, otherwise the drive's own memory.">
          <ard-cycle class="t-images" data-tip-ok label="New disk images go to"></ard-cycle></ard-field>
        <ard-field label="Label pictures" tip="Where label pictures are saved. Auto uses the SD card when it's in, otherwise the drive's own memory.">
          <ard-cycle class="t-labels" data-tip-ok label="New label pictures go to"></ard-cycle></ard-field>
        <p class="muted target-now" aria-live="polite"></p>
      </section>
      <section class="setup-only">
        <h2>Move disk images</h2>
        <p class="muted">Each image is copied, checked against the original, and only then is the original deleted.
          Disks in the drive (and the rest of their collection) stay where they are.</p>
        <div class="btn-row">
          <ard-button class="to-sd" icon="sd" tip="Move every disk image from the drive's memory to the SD card, to free the drive's memory.">Move all to the SD card</ard-button>
          <ard-button class="to-int" icon="drive" tip="Move every disk image from the SD card into the drive's own memory.">Move all to drive memory</ard-button>
        </div>
        <div class="btn-row">
          <ard-button class="lbl-to-sd" icon="label" tip="Move every label picture from the drive's memory to the SD card.">Move labels to the SD card</ard-button>
          <ard-button class="lbl-to-int" icon="label" tip="Move every label picture from the SD card into the drive's own memory.">Move labels to drive memory</ard-button>
        </div>
        <div class="moves" aria-live="polite"></div>
      </section>
      <section class="files-sec setup-only">
        <h2>Files</h2>
        <div class="btn-row files-nav">
          <ard-cycle class="vol-pick" label="Show the files on" tip="Which storage to look at."></ard-cycle>
          <ard-button class="up" icon="drawer" tip="Go up to the folder that holds this one.">Up</ard-button>
          <span class="crumb muted"></span>
        </div>
        <ard-table class="files" filter-tip="Type part of a name to show only matching files."></ard-table>
        <div class="no-files" hidden></div>
        <div class="btn-row">
          <ard-button class="download" icon="file" tip="Download the selected file to this computer.">Download</ard-button>
          <ard-button class="delete" danger tip="Delete the selected file for good. Files that are disks in the library are deleted from the Library instead.">Delete</ard-button>
        </div>
        <a class="dl" hidden download data-tip="Download.">download</a>
      </section>
      <p class="trash-link"></p>`;
    this.root = root;
    const $ = s => root.querySelector(s);
    this.$ = $;
    this.vol = 'internal';
    this.dir = '/';
    for (const c of [$('.t-images'), $('.t-labels')]) c.options = WHERE;
    $('.vol-pick').options = VOLS;
    $('.vol-pick').value = this.vol;
    $('.t-images').addEventListener('change', e => this.setTarget('storage.images', e.target.value));
    $('.t-labels').addEventListener('change', e => this.setTarget('storage.labels', e.target.value));
    $('.vol-pick').addEventListener('change', e => { this.vol = e.target.value; this.dir = '/'; this.loadFiles(); });
    $('.up').addEventListener('click', () => this.up());
    $('.eject').addEventListener('click', () => this.eject());
    $('.mount').addEventListener('click', () => this.mount());
    $('.format').addEventListener('click', () => this.format());
    $('.speed').addEventListener('click', () => this.speed());
    $('.to-sd').addEventListener('click', () => this.moveAll('internal', 'sd'));
    $('.to-int').addEventListener('click', () => this.moveAll('sd', 'internal'));
    $('.lbl-to-sd').addEventListener('click', () => this.moveAll('internal', 'sd', 'labels'));
    $('.lbl-to-int').addEventListener('click', () => this.moveAll('sd', 'internal', 'labels'));
    $('.download').addEventListener('click', () => this.download());
    $('.delete').addEventListener('click', () => this.remove());
    $('.orphans').addEventListener('click', e => this.orphanAction(e));
    const t = $('.files');
    t.columns = [
      { key: 'name', label: 'Name', tip: 'Sort by name. Click again to reverse.',
        render: r => `<span class="fname">${icon(r.dir ? 'drawer' : 'file', 'icon small')}${esc(r.name)}</span>`,
        sort: (a, b) => (b.dir - a.dir) || a.name.localeCompare(b.name) },
      { key: 'bytes', label: 'Size', tip: 'Sort by size. Click again to reverse.',
        render: r => (r.dir ? '' : esc(formatBytes(r.bytes))), sort: (a, b) => a.bytes - b.bytes },
      { key: 'mtime', label: 'Changed', tip: 'Sort by when it was last changed. Click again to reverse.',
        render: r => esc(r.mtime ? timeAgo(r.mtime) : ''), sort: (a, b) => String(a.mtime).localeCompare(String(b.mtime)) },
      { key: 'lib', label: 'Library', tip: 'Whether the file is a disk in the library. Sort by it.',
        render: r => this.libBadge(r), sort: (a, b) => this.libText(a).localeCompare(this.libText(b)), text: r => this.libText(r) },
    ];
    t.rowKey = r => r.name;
    t.addEventListener('select', () => this.drawFileButtons());
    t.addEventListener('activate', e => this.open(e.detail.row));
  }

  levelAware = true;  // drawn again when the UI level changes (the file list loads from Setup on)

  onShow() {
    this.watch('sd', () => this.load(), { now: false });
    this.watch('storage', () => this.load(), { now: false });
    this.watch('library.rev', () => this.loadFiles(), { now: false });
    this._offs.push(on('job', m => this.onJob(m)));
    this.load();
    this.loadFiles();
    this.loadJobs();
  }

  // ---------------------------------------------------------------- volumes
  async load() {
    const seq = (this.seq = (this.seq || 0) + 1);
    let s;
    try {
      s = await this.api.get('/api/storage');
    } catch (e) {
      if (seq === this.seq) this.$('.int-text').textContent = e.message;
      return;
    }
    if (seq !== this.seq) return;
    this.data = s;
    const $ = this.$;
    const i = s.internal;
    const gi = $('.g-int');
    gi.setAttribute('value', i.usedB);
    gi.setAttribute('max', i.totalB);
    gi.setAttribute('label', `${formatBytes(i.freeB)} free`);
    $('.int-text').textContent = `${formatBytes(i.usedB)} used of ${formatBytes(i.totalB)}.`;
    this.drawSd(s.sd);
    $('.t-images').value = s.targets.images;
    $('.t-labels').value = s.targets.labels;
    $('.target-now').textContent = s.targets.imagesError
      || (s.targets.imagesNow ? `New disk images go to ${volName(s.targets.imagesNow)} now.` : '');
    this.drawOrphans(s.orphans || []);
    $('.trash-link').innerHTML = s.trashBytes
      ? `The <a href="${href('/trash')}" data-tip="Open the Trashcan: deleted disks wait there until you empty it.">Trashcan</a> holds ${esc(formatBytes(s.trashBytes))}. Empty it to free that space.`
      : `The <a href="${href('/trash')}" data-tip="Open the Trashcan: deleted disks wait there until you empty it.">Trashcan</a> is empty.`;
    for (const b of [$('.to-sd'), $('.to-int'), $('.lbl-to-sd'), $('.lbl-to-int')]) {
      b.disabled = !s.sd.mounted;
      b.setAttribute('why', 'Put an SD card in first.');
    }
  }

  drawSd(sd) {
    const $ = this.$;
    const body = $('.sd-body');
    if (sd.mounted) {
      const used = Math.max(0, sd.totalB - sd.freeB);
      body.innerHTML = `
        <ard-gauge tip="How full the SD card is." value="${used}" max="${sd.totalB}" label="${esc(formatBytes(sd.freeB))} free"></ard-gauge>
        <dl class="facts">
          <dt>Card</dt><dd>${esc(sd.type)} ${esc(sd.name)}, ${esc(formatBytes(sd.cardB))}</dd>
          <dt>File system</dt><dd>${esc(sd.fs)}, ${esc(formatBytes(used))} used of ${esc(formatBytes(sd.totalB))}</dd>
          <dt>Speed</dt><dd>${esc(sd.mhz)} MHz${sd.bits ? `, ${esc(sd.bits)}-bit` : ''}</dd>
          <dt>Drive folder</dt><dd>${esc(sd.root)}</dd>
        </dl>`;
    } else if (sd.ejected) {
      body.innerHTML = `<ard-empty icon="sd" text="You can take the SD card out now." hint="Put a card back in and it is used again by itself."></ard-empty>`;
    } else if (sd.present) {
      body.innerHTML = `<ard-empty icon="sd" text="The SD card can't be used." hint="${esc(sd.error)}"></ard-empty>`;
    } else {
      body.innerHTML = `<ard-empty icon="sd" text="No SD card. Put one in and it will appear here." hint="The drive needs a FAT32 card (most cards up to 32 GB are)."></ard-empty>`;
    }
    const eject = $('.eject'), mount = $('.mount'), fmt = $('.format'), speed = $('.speed');
    eject.hidden = !sd.mounted;
    mount.hidden = !sd.ejected;
    fmt.hidden = !sd.mounted && !(sd.present && !sd.ejected);
    speed.hidden = !sd.mounted;
  }

  async setTarget(key, value) {
    try {
      await this.api.patch('/api/settings', { [key]: value });
      this.load();
    } catch (e) {
      toast(e.message, { level: 'error' });
      this.load();
    }
  }

  // ---------------------------------------------------------------- SD actions
  async eject() {
    const b = this.$('.eject');
    b.busy = true;
    try {
      const r = await this.api.post('/api/storage/sd/eject', {}, { timeout: 60000 });
      toast(r.message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
      this.load();
    }
  }

  async mount() {
    const b = this.$('.mount');
    b.busy = true;
    try {
      toast((await this.api.post('/api/storage/sd/mount', {}, { timeout: 30000 })).message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
      this.load();
    }
  }

  async format() {
    const sd = this.data?.sd || {};
    const go = await requester({
      title: 'Format card', danger: true, ok: 'Format', okTip: 'Erase the card and format it as FAT32.',
      cancelTip: 'Keep the card as it is.', confirmText: 'FORMAT',
      text: `Everything on the card will be erased${sd.name ? ` (${sd.type} ${sd.name})` : ''}, including disk images and label pictures on it. Disks in the library whose files are on the card will show as missing.`,
    });
    if (!go) return;
    const b = this.$('.format');
    b.busy = true;
    try {
      toast((await this.api.post('/api/storage/sd/format', { confirm: 'FORMAT' }, { timeout: 180000 })).message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
      this.load();
      this.loadFiles();
    }
  }

  async speed() {
    const b = this.$('.speed');
    b.busy = true;
    try {
      const r = await this.api.post('/api/storage/sd/speedtest', {}, { timeout: 120000 });
      await requester({ title: 'Speed test', cancel: null, ok: 'OK', okTip: 'Close this.',
        text: `The SD card wrote 4 MB at ${r.writeMBs} MB/s and read it back at ${r.readMBs} MB/s. A disk image (880 KB) takes about ${Math.round(880 / 1024 / r.readMBs * 1000)} ms to load.` });
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
      this.load();
    }
  }

  // ---------------------------------------------------------------- changes waiting for a card
  drawOrphans(list) {
    const ban = this.$('.orphans');
    ban.hidden = !list.length;
    ban.innerHTML = list.map(o => `<div class="orphan">
        <span>${icon('nopower', 'icon small')} The Amiga's changes to <strong>${esc(o.name)}</strong> (${o.sectors} ${o.sectors === 1 ? 'sector' : 'sectors'})
          weren't saved: its SD card was taken out ${esc(timeAgo(Date.now() - o.sinceS * 1000))}.
          ${o.otherCard ? 'The card in the drive now is a different one.' : 'Put the same card back to save them.'}</span>
        <span class="btn-row">
          <ard-button data-act="save" data-id="${o.id}" tip="Save the disk, with the changes, in the drive's own memory as a new disk in the library.">Save to drive memory</ard-button>
          <ard-button data-act="discard" data-id="${o.id}" tip="Throw the changes away. The disk on the card stays as it was before them.">Discard changes</ard-button>
        </span></div>`).join('');
  }

  async orphanAction(e) {
    const b = e.target.closest('ard-button[data-act]');
    if (!b) return;
    const o = (this.data?.orphans || []).find(x => String(x.id) === b.dataset.id);
    if (!o) return;
    if (b.dataset.act === 'discard' && !await requester({
      title: 'Discard changes', danger: true, ok: 'Discard', okTip: 'Throw the changes away for good.',
      cancelTip: 'Keep the changes waiting.',
      text: `Throw away the Amiga's changes to ${o.name}? They can't be got back. The disk on its card stays as it was.` })) return;
    b.busy = true;
    try {
      const r = await this.api.post(`/api/storage/orphans/${o.id}/${b.dataset.act}`, {}, { timeout: 60000 });
      toast(r.message);
    } catch (err) {
      toast(err.message, { level: 'error' });
    } finally {
      this.load();
    }
  }

  // ---------------------------------------------------------------- moves
  async moveAll(from, to, kind = 'images') {
    const labels = kind === 'labels';
    const b = this.$(`.${labels ? 'lbl-' : ''}${to === 'sd' ? 'to-sd' : 'to-int'}`);
    if (!await requester({ title: labels ? 'Move label pictures' : 'Move disk images', ok: 'Move', okTip: `Move them to ${volName(to)}.`,
      text: labels ? `Move every label picture from ${volName(from)} to ${volName(to)}? Each one is checked before its original is deleted.`
        : `Move every disk image from ${volName(from)} to ${volName(to)}? Each one is checked before its original is deleted. It takes about a second per disk.` })) return;
    b.busy = true;
    try {
      const r = await this.api.post('/api/storage/move-all', { from, to, kind }, { timeout: 30000 });
      toast(r.message);
      for (const s of r.skipped || []) toast(`${s.name}: ${s.why}`, { level: 'error' });
      this.loadJobs();
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async loadJobs() {
    try {
      const r = await this.api.get('/api/jobs');
      this.jobs = new Map((r.jobs || []).filter(j => j.state === 'queued' || j.state === 'running').map(j => [j.id, j]));
      this.drawJobs();
    } catch { /* the WebSocket fills it in */ }
  }

  onJob(m) {
    if (m.kind !== 'move') return;
    this.jobs = this.jobs || new Map();
    if (m.state === 'queued' || m.state === 'running') this.jobs.set(m.id, m);
    else {
      this.jobs.delete(m.id);
      if (m.state === 'failed') toast(`${m.name}: ${m.msg}`, { level: 'error' });
      if (!this.jobs.size) { toast(m.state === 'done' ? 'Moving finished.' : m.msg); this.load(); this.loadFiles(); }
    }
    this.drawJobs();
  }

  drawJobs() {
    const box = this.$('.moves');
    const list = [...(this.jobs || new Map()).values()];
    const run = list.find(j => j.state === 'running');
    if (!list.length) { box.innerHTML = ''; this.bar = null; return; }
    if (!this.bar) {
      box.innerHTML = `<ard-progress label=""></ard-progress>
        <div class="btn-row"><ard-button class="stop" tip="Stop moving. The disk being copied stays where it was; the rest aren't moved.">Stop</ard-button></div>`;
      this.bar = box.querySelector('ard-progress');
      box.querySelector('.stop').addEventListener('click', () => this.stopJobs());
    }
    const j = run || list[0];
    this.bar.label = `Moving ${j.name}${j.what === "label" ? "'s label" : ""} to ${volName(j.to)}${j.n > 1 ? ` (${j.k} of ${j.n})` : ''}…`;
    if (run) this.bar.update(run.done, run.total || 1);
  }

  async stopJobs() {
    for (const j of [...(this.jobs || new Map()).values()].sort((a, b) => b.id - a.id)) {
      try { await this.api.post(`/api/jobs/${j.id}/cancel`, {}); } catch { /* finished meanwhile */ }
    }
  }

  // ---------------------------------------------------------------- files
  libText(r) { return r.dir ? '' : r.inLibrary ? 'In library' : r.inTrash ? 'In the Trashcan' : r.system ? 'Library data' : 'Not in library'; }
  libBadge(r) {
    if (r.dir) return '';
    if (r.inLibrary) return `<span class="badge" data-tip="This file is disk ${esc(r.inLibrary)} in the library${r.inDrive ? ', in the drive now' : ''}.">In library${r.inDrive ? ', in the drive' : ''}</span>`;
    if (r.inTrash) return '<span class="badge" data-tip="This file belongs to a disk in the Trashcan.">In the Trashcan</span>';
    if (r.system) return '<span class="muted">Library data</span>';
    return '<span class="muted">Not in library</span>';
  }

  path(name) { return this.dir === '/' ? `/${name}` : `${this.dir}/${name}`; }

  async loadFiles() {
    if (!atLeast('setup')) return;  // the file browser is hidden at the Clean level
    const seq = (this.fseq = (this.fseq || 0) + 1);
    const t = this.$('.files');
    this.$('.vol-pick').value = this.vol;
    this.$('.crumb').textContent = `${this.vol === 'sd' ? 'SD card' : 'Drive memory'}: ${this.dir}`;
    this.$('.up').disabled = this.dir === '/';
    this.$('.up').setAttribute('why', 'This is the top folder.');
    let r;
    try {
      r = await this.api.get(`/api/storage/${this.vol}/files?dir=${encodeURIComponent(this.dir)}`);
    } catch (e) {
      if (seq !== this.fseq) return;
      t.rows = [];
      t.hidden = true;
      this.empty(e.message);
      this.drawFileButtons();
      return;
    }
    if (seq !== this.fseq) return;
    t.rows = r.entries;
    t.hidden = !r.entries.length;
    this.empty(r.entries.length ? '' : 'This folder is empty.');
    this.drawFileButtons();
  }

  empty(text) {
    const box = this.$('.no-files');
    box.hidden = !text;
    box.innerHTML = text ? `<ard-empty icon="drawer" text="${esc(text)}"></ard-empty>` : '';
  }

  up() {
    if (this.dir === '/') return;
    this.dir = this.dir.slice(0, this.dir.lastIndexOf('/')) || '/';
    this.loadFiles();
  }

  open(row) {
    if (!row) return;
    if (row.dir) { this.dir = this.path(row.name); this.loadFiles(); }
    else this.download(row);
  }

  drawFileButtons() {
    const sel = this.$('.files').selected;
    const one = sel.length === 1 ? sel[0] : null;
    const dl = this.$('.download'), del = this.$('.delete');
    dl.disabled = !one || one.dir;
    dl.setAttribute('why', 'Select one file first.');
    del.disabled = !one || !!one.inLibrary || !!one.inTrash || one.system || one.inDrive;
    del.setAttribute('why', !one ? 'Select one file or empty folder first.'
      : one.inLibrary ? 'This file is a disk in the library: delete it from the Library instead.'
      : one.inTrash ? 'This file belongs to a disk in the Trashcan: empty the Trashcan instead.'
      : 'This is the library itself: it can\'t be deleted.');
  }

  download(row = this.$('.files').selected[0]) {
    if (!row || row.dir) return;
    const a = this.$('.dl');
    a.href = `/api/storage/${this.vol}/file?path=${encodeURIComponent(this.path(row.name))}`;
    a.click();
  }

  async remove() {
    const row = this.$('.files').selected[0];
    if (!row) return;
    if (!await requester({ title: 'Delete', danger: true, ok: 'Delete', okTip: 'Delete it for good.', cancelTip: 'Keep it.',
      text: `Delete ${row.name} from ${volName(this.vol)} for good? It doesn't go to the Trashcan.` })) return;
    const b = this.$('.delete');
    b.busy = true;
    try {
      toast((await this.api.del(`/api/storage/${this.vol}/files?path=${encodeURIComponent(this.path(row.name))}`)).message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
      this.loadFiles();
      this.load();
    }
  }
}
