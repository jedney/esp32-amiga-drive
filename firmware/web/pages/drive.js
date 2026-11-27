// DF0: the drive right now. The disk in it (or the one going in), the controls (next, choose a
// disk, eject, insert a collection, save now), the head, motor and track activity, whether an
// emulator is using the drive, the disk's files and the drive's counters.
import Page from './page.js';
import { esc, formatBytes, icon, requester, toast } from '../core/ui.js';

const baseName = p => (p || '').replace(/^.*[/:]/, '').replace(/\.adf$/i, '');
const CYLS = 80;

// The front of an A1011-style drive, in theme colours. The slot holds a disk while one is in;
// the LED follows drive.led.
const DRIVE_ART = `
<svg class="drive-art" viewBox="0 0 240 72" role="img" aria-label="The drive">
  <rect class="body" x="2" y="6" width="236" height="60"/>
  <rect class="face" x="8" y="12" width="224" height="48"/>
  <rect class="slot" x="44" y="26" width="132" height="10"/>
  <rect class="art-disk" x="50" y="28" width="120" height="6"/>
  <rect class="art-eject" x="186" y="42" width="28" height="10"/>
  <rect class="art-led" x="20" y="44" width="12" height="5"/>
  <text x="20" y="40">DF0:</text>
</svg>`;

// Empty drive: a disk going into the slot.
const INSERT_ART = `
<svg class="insert-art" viewBox="0 0 64 64" aria-hidden="true">
  <rect class="disk-body" x="16" y="4" width="32" height="34"/>
  <rect class="disk-shutter" x="24" y="4" width="16" height="11"/>
  <rect class="disk-label" x="20" y="22" width="24" height="13"/>
  <path class="arrow" d="M28 42h8v8h6l-10 10-10-10h6z"/>
</svg>`;

const age = s => (s >= 60 ? 'over a minute ago' : s === 0 ? 'just now' : `${s} s ago`);

export default class DrivePage extends Page {
  render(root) {
    root.innerHTML = `
      <section class="df0-now">
        ${DRIVE_ART}
        <div class="df0-info" aria-live="polite">
          <h2 class="df0-set"></h2>
          <p class="df0-disk"></p>
          <p class="df0-vol"></p>
          <p class="df0-path muted"></p>
          <p class="df0-gap" hidden></p>
          <div class="df0-empty" hidden>${INSERT_ART}<p>No disk.</p></div>
        </div>
      </section>
      <div class="btn-row df0-controls">
        <ard-button class="next" icon="disk" tip="Swap to the next disk of this collection, like pressing the button on the drive.">Next disk</ard-button>
        <span class="select-wrap"><select class="choose" data-tip="Put a specific disk of this collection in." aria-label="Choose disk"></select></span>
        <ard-button class="eject" tip="Take the disk out. The drive stays empty until you insert another.">Eject</ard-button>
        <ard-button class="insert" icon="drawer" tip="Put the first disk of a collection in. Opens a list to choose from.">Insert…</ard-button>
        <ard-button class="save" hidden tip="Write the Amiga's changes to storage now, instead of waiting a moment.">Save now</ard-button>
      </div>

      <section class="df0-activity"><h2>Activity</h2>
        <div class="host" data-tip="An emulator (or the Greaseweazle tools) has the drive's USB port open and is using it.">
          <span class="host-state"></span> <span class="host-detail muted"></span>
        </div>
        <div class="head-row">
          <span class="motor" data-tip="The disk spins while the computer reads or writes it."><span class="spinner" aria-hidden="true"></span><span class="motor-text"></span></span>
          <span class="head-text"></span>
        </div>
        <div class="headbar" data-tip="Where the drive's head is: cylinder 0 at the edge of the disk, 79 near the middle."><i></i></div>
        <div class="trackmap" role="img" aria-label="Track activity: recent reads and writes on each track">
          <div class="tm-row" data-head="0"></div><div class="tm-row" data-head="1"></div>
        </div>
        <p class="tm-key muted"><span class="k read"></span> read <span class="k write"></span> written, fading over a minute. Top row head 0, bottom row head 1.</p>
      </section>

      <section class="df0-files"><h2>Disk contents</h2>
        <div class="files-head"></div>
        <ard-table class="files" filter-tip="Type part of a name to show only matching files."></ard-table>
      </section>

      <details class="df0-stats"><summary data-tip="Counters of everything the drive has done since it started.">Statistics</summary>
        <ard-button class="stats-refresh" tip="Fetch the counters again.">Refresh</ard-button>
        <dl class="facts stats"></dl>
      </details>`;
    this.root = root;
    const $ = s => root.querySelector(s);
    this.$ = $;

    // The track map: 80 cylinders x 2 heads.
    for (const row of root.querySelectorAll('.tm-row')) {
      row.innerHTML = Array.from({ length: CYLS }, (_, c) => `<i data-c="${c}" data-tip=""></i>`).join('');
    }
    this.cells = [...root.querySelectorAll('.tm-row[data-head="0"] i'), ...root.querySelectorAll('.tm-row[data-head="1"] i')];

    $('.next').addEventListener('click', () => this.act($('.next'), '/api/drive/next'));
    $('.eject').addEventListener('click', () => this.act($('.eject'), '/api/drive/eject'));
    $('.save').addEventListener('click', () => this.save());
    $('.insert').addEventListener('click', () => this.chooseCollection());
    $('.choose').addEventListener('change', e => {
      const d = this.store.get('drive');
      const disk = Number(e.target.value);
      if (d?.set && disk) this.insert(d.set, disk);
    });
    $('.stats-refresh').addEventListener('click', () => this.loadStats());
    $('.df0-stats').addEventListener('toggle', e => { if (e.target.open) this.loadStats(); });

    const files = $('.files');
    files.columns = [
      { key: 'name', label: 'Name', tip: 'Sort by name. Click again to reverse.',
        render: f => `<span class="fname">${icon(f.kind === 'dir' ? 'drawer' : 'file', 'icon small')}${esc(f.name)}</span>${f.bad ? ' <span class="badge" data-tip="This entry\'s block is damaged (its checksum is wrong).">damaged</span>' : ''}` },
      { key: 'size', label: 'Size', tip: 'Sort by size. Click again to reverse.',
        render: f => (f.kind === 'file' ? esc(formatBytes(f.size)) : f.kind === 'dir' ? 'drawer' : esc(f.kind)),
        sort: (a, b) => (a.kind === 'file' ? a.size : -1) - (b.kind === 'file' ? b.size : -1) },
    ];
    files.rowKey = f => f.name;
  }

  onShow() {
    this.watch('drive', d => this.draw(d || {}));
    this.watch('tracks', t => this.drawTracks(t));
    // The file list: again when another disk goes in, or once the Amiga's changes are saved.
    this.watch('drive', d => {
      const key = d ? `${d.present}|${d.loading}|${d.path}|${d.volume}|${d.unsavedSectors > 0}` : '';
      if (key !== this.dirKey) { this.dirKey = key; this.loadDir(); }
    });
    if (this.$('.df0-stats').open) this.loadStats();
  }

  // ---------------------------------------------------------------- the drive now
  draw(d) {
    const $ = this.$;
    const art = this.root.querySelector('.drive-art');
    art.dataset.disk = d.present && !d.loading ? 'in' : 'out';
    art.dataset.led = d.led === 'saving' ? (d.present ? 'blue' : 'off') : (d.led || 'off');

    const has = d.present && !d.loading;
    const setName = d.quick ? `Quick insert: ${(d.set || '').replace(/^\(quick\) /, '')}` : d.set;
    $('.df0-set').textContent = setName || (has ? 'Disk' : 'No collection');
    $('.df0-set').dataset.tip = d.quick ? 'A single disk put in on its own, not as part of a collection.'
      : d.set ? `The collection in the drive: ${d.set}.` : 'No collection is in the drive.';
    $('.df0-disk').textContent = d.count ? `Disk ${d.disk || d.pending || '–'} of ${d.count}` : '';
    const vol = [];
    if (has) {
      vol.push(d.volume ? esc(d.volume) : '<span class="muted">(no AmigaDOS volume)</span>');
      vol.push(d.hd ? 'HD' : 'DD');
      if (d.writeProtected) vol.push(`<span class="wp" data-tip="Write-protected: the Amiga can read this disk but can't change it.">${icon('lock', 'icon small')} write-protected</span>`);
    }
    $('.df0-vol').innerHTML = vol.join(' · ');
    $('.df0-path').textContent = has ? d.path : '';
    const gap = $('.df0-gap');
    if (d.pending && !d.present) {
      gap.hidden = false;
      gap.textContent = `Changing to disk ${d.pending}… ${(d.gapMs / 1000).toFixed(1)} s`;
    } else if (d.loading) {
      gap.hidden = false;
      gap.textContent = 'Loading…';
    } else {
      gap.hidden = true;
    }
    const empty = $('.df0-empty');
    empty.hidden = has || d.loading || !!d.pending;
    empty.dataset.tip = 'The drive is empty. Choose Insert… to put a collection in, or press the button on the drive.';

    // Controls
    const noSet = !d.set;
    const next = $('.next');
    next.disabled = noSet;
    next.setAttribute('why', 'There is no collection in the drive. Insert one first.');
    $('.eject').disabled = !has && !d.pending;
    $('.eject').setAttribute('why', 'The drive is already empty.');
    $('.save').hidden = !(d.unsavedSectors > 0);
    const sel = $('.choose');
    const paths = d.disks || [];
    const opts = noSet ? '<option value="">Choose disk…</option>'
      : `<option value="">Choose disk…</option>${paths.map((p, i) => `<option value="${i + 1}">Disk ${i + 1}: ${esc(baseName(p))}</option>`).join('')}`;
    if (sel.dataset.opts !== opts) { sel.innerHTML = opts; sel.dataset.opts = opts; }
    sel.value = '';
    sel.parentElement.hidden = noSet || paths.length < 2;  // nothing to choose from

    // Head and motor
    $('.motor').classList.toggle('on', !!d.motor);
    $('.motor-text').textContent = d.motor ? 'Motor on' : 'Motor off';
    const unit = d.unit >= 0 ? `drive ${d.unit} selected` : 'no drive selected';
    $('.head-text').textContent = `Cylinder ${d.cyl ?? 0}, head ${d.side ?? 0}, ${unit}`;
    $('.headbar').style.setProperty('--pos', Math.min(CYLS - 1, Math.max(0, d.cyl || 0)) / (CYLS - 1));
    this.curTrack = (d.cyl || 0) * 2 + (d.side || 0);
    for (const c of this.root.querySelectorAll('.trackmap i.cur')) c.classList.remove('cur');
    this.cellFor(this.curTrack)?.classList.add('cur');

    // Host connection
    const u = d.usb || {};
    const hs = $('.host-state'), hd = $('.host-detail');
    hs.dataset.state = u.emulator ? 'emulator' : u.mounted ? 'pc' : 'none';
    hs.innerHTML = u.emulator ? `${icon('computer', 'icon small')} Emulator connected`
      : u.mounted ? `${icon('plug', 'icon small')} No emulator` : 'USB not connected';
    const bus = { ibmpc: 'IBM PC bus', shugart: 'Shugart bus' }[d.bus] || 'no bus chosen';
    hd.textContent = `DTR ${u.dtr ? 'on' : 'off'}, ${bus}`;
  }

  cellFor(track) { return this.cells[(track & 1) * CYLS + (track >> 1)]; }

  drawTracks(t) {
    if (!t?.read) return;
    for (let tr = 0; tr < 160; tr++) {
      const c = this.cellFor(tr);
      if (!c) continue;
      const r = t.read[tr], w = t.write[tr];
      const write = w < 60 && w <= r;
      const s = write ? w : r;
      c.className = s < 60 ? (write ? 'w' : 'r') : '';
      if (tr === this.curTrack) c.classList.add('cur');
      c.style.setProperty('--glow', s < 60 ? (1 - s / 60).toFixed(2) : 0);
      const parts = [];
      if (r < 60) parts.push(`read ${age(r)}`);
      if (w < 60) parts.push(`written ${age(w)}`);
      c.dataset.tip = `Cylinder ${tr >> 1}, head ${tr & 1}: ${parts.join(', ') || 'not used in the last minute'}.`;
    }
  }

  // ---------------------------------------------------------------- actions
  async act(btn, path, body = {}) {
    btn.busy = true;
    try {
      await this.api.post(path, body);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      btn.busy = false;
    }
  }

  insert(set, disk = 0) { return this.act(this.$('.insert'), '/api/drive/insert', { set, disk }); }

  async save() {
    const b = this.$('.save');
    b.busy = true;
    try {
      const r = await this.api.post('/api/drive/sync', {}, { timeout: 40000 });
      toast(r.saved ? 'Changes saved.' : r.message, { level: r.saved ? 'info' : 'error' });
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  // The library's collections, searchable by name or title; one that can't go in (a disk in the
  // Trashcan) is shown greyed with the reason as its tip.
  async chooseCollection() {
    let colls;
    try {
      colls = (await this.api.get('/api/collections')).collections;
    } catch (e) {
      toast(e.message, { level: 'error' });
      return;
    }
    let chosen = null;
    const list = colls.map(c => {
      const n = `${c.count} ${c.count === 1 ? 'disk' : 'disks'}`;
      const tip = c.blocked ? c.blocked : `Put the first disk of ${c.name} in the drive.`;
      const title = c.title && c.title !== c.name ? ` <span class="muted">${esc(c.title)}</span>` : '';
      return `<button type="button" class="set-item" data-id="${esc(c.id)}" data-find="${esc(`${c.name} ${c.title}`.toLowerCase())}"
        ${c.blocked ? 'aria-disabled="true"' : ''} data-tip="${esc(tip)}">${icon('disk', 'icon small')} <span>${esc(c.name)}${title}</span>
        <span class="muted">${c.blocked ? 'a disk is in the Trashcan' : n}</span></button>`;
    }).join('');
    const p = requester({
      title: 'Insert a collection', ok: 'Close', okTip: 'Close this list and change nothing.', cancel: null,
      html: `<search><input type="search" class="set-filter" placeholder="Search" aria-label="Search collections"
          data-tip="Type part of a name or title to show only matching collections."></search>
        <div class="set-list">${list || '<p class="muted">The drive has no collections.</p>'}</div>`,
    });
    const d = document.querySelector('dialog.requester:last-of-type');
    const filter = d.querySelector('.set-filter');
    filter.addEventListener('input', () => {
      const words = filter.value.trim().toLowerCase().split(/\s+/).filter(Boolean);
      for (const b of d.querySelectorAll('.set-item')) b.hidden = !words.every(w => b.dataset.find.includes(w));
    });
    d.querySelector('.set-list').addEventListener('click', e => {
      const b = e.target.closest('.set-item');
      if (!b || b.getAttribute('aria-disabled') === 'true') return;
      chosen = b.dataset.id;
      d.close();
    });
    requestAnimationFrame(() => filter.focus());
    await p;
    if (chosen) this.act(this.$('.insert'), `/api/collections/${encodeURIComponent(chosen)}/insert`);
  }

  // ---------------------------------------------------------------- files and counters
  async loadDir() {
    const head = this.$('.files-head'), table = this.$('.files');
    const seq = (this.dirSeq = (this.dirSeq || 0) + 1);
    let r;
    try {
      r = await this.api.get('/api/drive/dir');
    } catch (e) {
      if (seq === this.dirSeq) head.innerHTML = `<p>${esc(e.message)}</p>`;
      return;
    }
    if (seq !== this.dirSeq) return;
    if (!r.present) {
      head.innerHTML = `<p class="muted">${r.loading ? 'The disk is still loading.' : 'No disk in the drive.'}</p>`;
      table.hidden = true;
      return;
    }
    table.hidden = !r.ok;
    if (!r.ok) {
      head.innerHTML = `<p>${r.dos ? `An AmigaDOS (${esc(r.dos)}) disk, but its files can't be listed: ` : 'This disk has no AmigaDOS files: '}${esc(r.error || 'not a DOS disk')}.</p>
        <p class="muted">Games often use their own disk format; that's normal.</p>`;
      return;
    }
    const usable = r.totalBlocks - 2, used = usable - r.freeBlocks;
    const gauge = r.bitmapValid
      ? `<ard-gauge tip="How full the disk is: ${esc(formatBytes(r.freeBlocks * 512))} free." value="${used}" max="${usable}"
           label="${esc(formatBytes(r.freeBlocks * 512))} free of ${esc(formatBytes(usable * 512))}"></ard-gauge>`
      : '<p class="muted">Free space unknown: the Amiga checks the disk when it next uses it.</p>';
    head.innerHTML = `<p><strong>${esc(r.volume)}</strong> <span class="muted">${esc(r.dos)}, ${r.entries.length} ${r.entries.length === 1 ? 'entry' : 'entries'}${r.badBlocks ? `, ${r.badBlocks} damaged` : ''}${r.unsaved ? ', includes changes not yet saved' : ''}</span></p>${gauge}`;
    table.rows = r.entries;
  }

  async loadStats() {
    const dl = this.$('.stats');
    try {
      const s = await this.api.get('/api/drive/stats');
      const rows = [
        ['Disk changes', `${s.inserts} inserted, ${s.ejects} ejected, ${s.buttonPresses} button presses`],
        ['Head', `${s.seeks} seeks, ${s.steps} steps (${s.stepsIn} in, ${s.stepsOut} out), ${s.directionChanges} direction changes`],
        ['Step rate', `${s.stepsPerSecond} steps a second (last seek); ${s.seekTimeMs} ms seeking`],
        ['Motor', `${s.motorOn ? 'on' : 'off'}; ${s.motorStarts} starts, ${s.motorRunS} s running`],
        ['Reads', `${s.reads} tracks, ${s.readKB} KB of flux in ${s.readTimeMs} ms`],
        ['Writes', `${s.writes} tracks, ${s.sectorsWritten} sectors changed, ${s.erases} erases`],
        ['Saving', `${s.flushes} saves, ${s.flushedSectors} sectors (longest ${s.flushMsMax} ms); ${s.flushFailures} failed`],
        ['Loading', `${s.loads} disks loaded (longest ${s.loadMsMax} ms)`],
        ['Disk-change line', `set ${s.dskchgSets} times, cleared ${s.dskchgClears} times`],
        ['Controller', `${s.resets} resets, ${s.commsResets} connection resets, ${s.watchdogs} motor timeouts, ${s.abandoned} abandoned transfers`],
      ];
      dl.innerHTML = rows.map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(v)}</dd>`).join('');
    } catch (e) {
      dl.innerHTML = `<dd>${esc(e.message)}</dd>`;
    }
  }
}
