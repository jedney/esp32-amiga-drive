// Library: every disk image on the drive. Search and filter (on the page: the whole list is
// fetched once and refetched when library.rev moves), a list or icons, actions on a selection,
// a detail panel per disk, and adding disks: drag files, folders, .adz or .zip anywhere onto the
// window, or use the buttons; blank formatted disks; a rescan of the storage for files copied on
// a PC. docs/web-api.md §8, docs/WEB_UI.md.
import Page from './page.js';
import { on } from '../core/ws.js';
import { href, navigate } from '../core/router.js';
import { esc, formatBytes, icon, requester, timeAgo, toast } from '../core/ui.js';
import { fold } from '../core/fold.js';
import { UploadQueue, CONVERT_TIP } from '../core/uploads.js';
import { artwork, catalogueOn, describe, diskOf, entry } from '../core/catalogue.js';
import { filesFromDrop } from '../components/ard-dropzone.js';
import { chooseTitle, offerCollections, pickCollection } from './library-shared.js';

const WHERE = [
  { value: 'all', label: 'Everywhere', tip: 'Disks wherever they are kept.' },
  { value: 'internal', label: 'Drive memory', tip: 'Only disks in the drive\'s own memory.' },
  { value: 'sd', label: 'SD card', tip: 'Only disks on the SD card.' },
  { value: 'program', label: 'Built-in', tip: 'Only the disks built into the firmware.' },
];
const TYPE = [
  { value: 'all', label: 'All', tip: 'Every size of disk.' },
  { value: 'dd', label: 'DD', tip: 'Only double-density disks (880 KB), the usual kind.' },
  { value: 'hd', label: 'HD', tip: 'Only high-density disks (1.76 MB).' },
];
const SHOW = [
  { value: 'all', label: 'All', tip: 'Every disk.' },
  { value: 'unassigned', label: 'Not in a collection', tip: 'Only disks no collection uses yet.' },
  { value: 'missing', label: 'Missing', tip: 'Only disks whose file isn\'t there (an SD card taken out, say).' },
  { value: 'readonly', label: 'Write-protected', tip: 'Only disks the Amiga can\'t write to.' },
];
const VIEW = [
  { value: 'list', label: 'List', tip: 'A list you can sort by any column.' },
  { value: 'icons', label: 'Icons', tip: 'Disk icons, like a Workbench window.' },
];
const TARGETS = [
  { value: 'auto', label: 'Automatic', tip: 'The SD card when it\'s in, otherwise the drive\'s own memory (Storage settings).' },
  { value: 'internal', label: 'Drive memory', tip: 'The drive\'s own memory.' },
  { value: 'sd', label: 'SD card', tip: 'The SD card.' },
];
const LOC = { internal: 'Drive memory', sd: 'SD card', program: 'Built-in' };
const LOC_TIP = { internal: 'Kept in the drive\'s own memory.', sd: 'Kept on the SD card.', program: 'Built into the firmware: always write-protected.' };
const FS = [
  { value: 'OFS', label: 'OFS', tip: 'The original Amiga file system: every Amiga can read it. Best for game saves.' },
  { value: 'FFS', label: 'FFS', tip: 'The Fast File System: holds a little more, needs Kickstart 2.0 or later.' },
  { value: 'OFS-INTL', label: 'OFS-INTL', tip: 'OFS with international (accented) file names.' },
  { value: 'FFS-INTL', label: 'FFS-INTL', tip: 'FFS with international (accented) file names.' },
];
const STATUS = {
  reading: 'Reading…', checking: 'Checking…', ready: 'Waiting', uploading: 'Sending', saving: 'Saving…', done: 'Added',
  duplicate: 'Already there', refused: 'Not added', failed: 'Failed', cancelled: 'Stopped',
};
const baseName = p => (p || '').replace(/^.*[/:]/, '');

export default class LibraryPage extends Page {
  constructor() {
    super();
    this.queue = new UploadQueue();
    this.queue.addEventListener('change', () => this.drawQueue());
    this.queue.addEventListener('finished', e => this.queueFinished(e.detail.items));
    this.disks = [];
    this.colls = [];
    this.filters = { where: 'all', type: 'all', show: 'all', view: 'list', q: '' };
    try { this.filters.view = localStorage.getItem('ard.libView') || 'list'; } catch { /* private window */ }
    this.iconSel = new Set();
    addEventListener('beforeunload', e => {
      if (this.queue.busy) { e.preventDefault(); e.returnValue = ''; }
    });
  }

  render(root) {
    root.innerHTML = `
      <div class="lib-layout">
        <div class="lib-main">
          <div class="lib-tools">
            <search class="lib-search"><input type="search" class="q" placeholder="Search names, titles, volumes, keywords…" aria-label="Search the library"
              data-tip="Type words to find disks: every word must appear in the name, title, file name, volume, keywords, publisher or a collection's name."></search>
            <div class="btn-row lib-filters">
              <span class="filter"><span class="muted">Where</span> <ard-cycle class="f-where" label="Where" tip="Show disks from one place only."></ard-cycle></span>
              <span class="filter"><span class="muted">Type</span> <ard-cycle class="f-type" label="Type" tip="Show disks of one size only."></ard-cycle></span>
              <span class="filter"><span class="muted">Show</span> <ard-cycle class="f-show" label="Show" tip="Show only some of the disks."></ard-cycle></span>
              <span class="filter"><span class="muted">View</span> <ard-cycle class="f-view" label="View" tip="Show the disks as a list or as icons."></ard-cycle></span>
            </div>
            <div class="btn-row lib-actions">
              <ard-button class="add" icon="disk" tip="Choose Amiga disk images on this computer to add: ADF files, or ADZ and ZIP files with ADFs inside.">Add disks…</ard-button>
              <ard-button class="add-folder" icon="drawer" tip="Choose a folder: every disk image in it, and in the folders inside it, is added.">Add a folder…</ard-button>
              <ard-button class="blank" icon="floppy" tip="Make an empty, formatted disk — handy for game saves.">New blank disk…</ard-button>
              <ard-button class="rescan" icon="cycle" tip="Look for disk images copied onto the SD card (or into the drive's memory) that aren't in the library yet, and for disks whose files have gone.">Rescan storage</ard-button>
            </div>
            <input type="file" class="pick-files" multiple accept=".adf,.adz,.gz,.zip,.dms,.ipf" data-tip-ok hidden>
            <input type="file" class="pick-folder" webkitdirectory multiple data-tip-ok hidden>
          </div>
          <div class="sel-bar" hidden>
            <p class="sel-count" aria-live="polite"></p>
            <div class="btn-row">
              <ard-button data-act="addto" icon="drawer" tip="Add the selected disks to a collection you choose.">Add to collection…</ard-button>
              <ard-button data-act="make" icon="drawer" tip="Make a new collection of the selected disks, in this order.">Make a collection</ard-button>
              <ard-button data-act="tosd" icon="sd" tip="Move the selected disks' files to the SD card. Each is checked before its original is deleted.">Move to SD card</ard-button>
              <ard-button data-act="toint" icon="drive" tip="Move the selected disks' files into the drive's own memory.">Move to drive memory</ard-button>
              <ard-button data-act="ro" icon="lock" tip="Write-protect the selected disks: the Amiga can read them but not change them.">Write-protect</ard-button>
              <ard-button data-act="rw" tip="Let the Amiga write to the selected disks again.">Allow writing</ard-button>
              <ard-button data-act="download" icon="file" tip="Download the selected disks' images to this computer, one after another.">Download</ard-button>
              <ard-button data-act="delete" icon="trashcan" danger tip="Move the selected disks to the Trashcan. They can be put back until it is emptied.">Delete</ard-button>
            </div>
          </div>
          <section class="queue" hidden aria-label="Adding disks">
            <h2>Adding disks</h2>
            <div class="btn-row queue-head">
              <span class="filter"><span class="muted">Save to</span> <ard-cycle class="q-target" label="Save new disks to" tip="Where the new disks are kept."></ard-cycle></span>
              <ard-button class="q-clear" tip="Take the finished rows off this list. Disks already added stay in the library.">Clear finished</ard-button>
            </div>
            <ard-progress class="q-total" label=""></ard-progress>
            <ul class="queue-rows"></ul>
          </section>
          <section class="rescan-box" hidden aria-label="Rescan"></section>
          <p class="lib-summary muted" aria-live="polite"></p>
          <ard-table class="disks"></ard-table>
          <div class="icon-grid" role="listbox" aria-label="Disks" aria-multiselectable="true" hidden></div>
          <div class="lib-empty" hidden></div>
        </div>
        <aside class="detail" hidden aria-label="Disk details"></aside>
      </div>
      <div class="drop-over" hidden>${icon('floppy', 'icon big')}<p>Drop disk images here to add them to the library.</p></div>`;
    this.root = root;
    const $ = s => root.querySelector(s);
    this.$ = $;
    const cyc = [['.f-where', WHERE, 'where'], ['.f-type', TYPE, 'type'], ['.f-show', SHOW, 'show'], ['.f-view', VIEW, 'view']];
    for (const [sel, opts, key] of cyc) {
      const c = $(sel);
      c.options = opts;
      c.value = this.filters[key];
      c.addEventListener('change', () => {
        this.filters[key] = c.value;
        if (key === 'view') try { localStorage.setItem('ard.libView', c.value); } catch { /* fine */ }
        this.draw();
      });
    }
    $('.q-target').options = TARGETS;
    $('.q-target').value = this.queue.target;
    $('.q-target').addEventListener('change', e => { this.queue.target = e.target.value; });
    $('.q-clear').addEventListener('click', () => this.queue.clearFinished());
    $('.q').addEventListener('input', e => { this.filters.q = e.target.value; this.draw(); });
    $('.add').addEventListener('click', () => $('.pick-files').click());
    $('.add-folder').addEventListener('click', () => $('.pick-folder').click());
    for (const inp of [$('.pick-files'), $('.pick-folder')]) {
      inp.addEventListener('change', () => {
        this.addFiles([...inp.files].map(f => ({ file: f, path: f.webkitRelativePath || f.name })));
        inp.value = '';
      });
    }
    $('.blank').addEventListener('click', () => this.newBlank());
    $('.rescan').addEventListener('click', () => this.rescan());
    $('.sel-bar').addEventListener('click', e => { const b = e.target.closest('ard-button[data-act]'); if (b) this.act(b.dataset.act, b); });
    $('.queue-rows').addEventListener('click', e => this.queueAction(e));
    $('.queue-rows').addEventListener('change', e => this.queueChoice(e));
    $('.rescan-box').addEventListener('click', e => this.rescanAction(e));
    $('.detail').addEventListener('click', e => this.detailClick(e));
    $('.detail').addEventListener('change', e => this.detailChange(e));
    $('.detail').addEventListener('keydown', e => {
      if (e.key === 'Enter' && e.target.classList.contains('kw-add')) { e.preventDefault(); this.addKeyword(e.target); }
    });
    $('.lib-empty').addEventListener('action', () => $('.pick-files').click());

    const t = $('.disks');
    t.columns = [
      { key: 'icon', label: '', tip: 'Sort by where the disk is kept.', width: '2.5rem', render: r => this.statusIcons(r), sort: (a, b) => a.location.localeCompare(b.location), text: () => '' },
      { key: 'name', label: 'Name', tip: 'Sort by name. Click again to reverse.', render: r => esc(r.name) },
      { key: 'title', label: 'Title', tip: 'Sort by title. Click again to reverse.', render: r => esc(r.title || r.catalogue?.name || '') },
      { key: 'hd', label: 'Size', tip: 'Sort by size: DD (880 KB) or HD (1.76 MB).', render: r => (r.bytes ? (r.hd ? 'HD' : 'DD') : ''), sort: (a, b) => a.hd - b.hd },
      { key: 'volume', label: 'Volume', tip: 'Sort by the disk\'s AmigaDOS name. Click again to reverse.' },
      { key: 'location', label: 'Where', tip: 'Sort by where the disk is kept.', render: r => `<span class="badge" data-tip="${esc(LOC_TIP[r.location] || '')}">${esc(LOC[r.location] || r.location)}</span>` },
      { key: 'colls', label: 'Collections', tip: 'Sort by the collections that use the disk.', render: r => esc(this.collNames(r.id)), text: r => this.collNames(r.id), sort: (a, b) => this.collNames(a.id).localeCompare(this.collNames(b.id)) },
      { key: 'added', label: 'Added', tip: 'Sort by when the disk was added.', render: r => esc(r.added ? timeAgo(r.added) : ''), sort: (a, b) => String(a.added).localeCompare(String(b.added)) },
    ];
    t.rowKey = r => r.id;
    t.addEventListener('select', () => this.drawSelection());
    t.addEventListener('activate', e => this.open(e.detail.row.id));
    const grid = $('.icon-grid');
    grid.addEventListener('click', e => this.iconClick(e));
    grid.addEventListener('dblclick', e => { const b = e.target.closest('[data-id]'); if (b) this.open(b.dataset.id); });
    grid.addEventListener('keydown', e => { if (e.key === 'Enter') { const b = e.target.closest('[data-id]'); if (b) this.open(b.dataset.id); } });

    // Drop anywhere in the Library window.
    const win = root.closest('ard-window') || root;
    let depth = 0;
    const over = $('.drop-over');
    const isFiles = e => e.dataTransfer?.types?.includes('Files');
    win.addEventListener('dragenter', e => { if (!isFiles(e)) return; e.preventDefault(); depth++; over.hidden = false; });
    win.addEventListener('dragleave', () => { if (--depth <= 0) { depth = 0; over.hidden = true; } });
    win.addEventListener('dragover', e => { if (isFiles(e)) { e.preventDefault(); e.dataTransfer.dropEffect = 'copy'; } });
    win.addEventListener('drop', async e => {
      if (!isFiles(e)) return;
      e.preventDefault();
      depth = 0;
      over.hidden = true;
      this.addFiles(await filesFromDrop(e.dataTransfer));
    });
  }

  onShow(params) {
    this.watch('library.rev', () => this.load(), { now: false });
    this.watch('drive.path', () => this.load(), { now: false });
    this._offs.push(on('job', m => this.onJob(m)));
    this.load().then(() => { if (params?.[0]) this.open(params[0]); });
    this.drawQueue();
  }

  // ---------------------------------------------------------------- data
  async load() {
    const seq = (this.seq = (this.seq || 0) + 1);
    try {
      const [d, c] = await Promise.all([this.api.get('/api/disks', { timeout: 30000 }), this.api.get('/api/collections')]);
      if (seq !== this.seq) return;
      this.disks = d.disks;
      this.colls = c.collections;
      this.byDisk = new Map();
      for (const col of this.colls) for (const id of col.disks) {
        if (!this.byDisk.has(id)) this.byDisk.set(id, []);
        this.byDisk.get(id).push(col);
      }
    } catch (e) {
      if (seq === this.seq) this.$('.lib-summary').textContent = e.message;
      return;
    }
    this.draw();
    if (this.detailId) this.open(this.detailId, { quiet: true });
  }

  collNames(id) { return (this.byDisk?.get(id) || []).map(c => c.name).join(', '); }

  visible() {
    const f = this.filters, words = fold(f.q).split(' ').filter(Boolean);
    return this.disks.filter(d => {
      if (f.where !== 'all' && d.location !== f.where) return false;
      if (f.type === 'dd' && (d.hd || !d.bytes)) return false;
      if (f.type === 'hd' && !d.hd) return false;
      if (f.show === 'unassigned' && d.inSets) return false;
      if (f.show === 'missing' && !d.missing) return false;
      if (f.show === 'readonly' && !d.readOnly) return false;
      if (!words.length) return true;
      const text = fold([d.name, d.title, baseName(d.path), d.volume, d.publisher, (d.keywords || []).join(' '), d.catalogue?.name, this.collNames(d.id)].join(' '));
      return words.every(w => text.includes(w));
    });
  }

  statusIcons(d) {
    const parts = [];
    if (d.inserted) parts.push(`<span data-tip="In the drive now.">${icon('floppy', 'icon small')}</span>`);
    else parts.push(`<span data-tip="${esc(LOC_TIP[d.location] || 'A disk image.')}">${icon(d.location === 'sd' ? 'sd' : 'disk', 'icon small')}</span>`);
    if (d.missing) parts.push('<span class="badge warn" data-tip="The disk\'s file isn\'t there: is the SD card in?">missing</span>');
    if (d.readOnly) parts.push(`<span data-tip="${d.system ? 'Built into the firmware: always write-protected.' : 'Write-protected: the Amiga can\'t change it.'}">${icon('lock', 'icon small')}</span>`);
    return `<span class="st-icons">${parts.join('')}</span>`;
  }

  draw() {
    const $ = this.$;
    const rows = this.visible();
    const list = this.filters.view === 'list';
    const t = $('.disks'), grid = $('.icon-grid'), empty = $('.lib-empty');
    t.rows = rows;
    t.hidden = !list || !rows.length;
    grid.hidden = list || !rows.length;
    if (!list) this.drawIcons(rows);
    const n = this.disks.length;
    $('.lib-summary').textContent = !n ? '' : rows.length === n ? `${n} ${n === 1 ? 'disk' : 'disks'}.`
      : `${rows.length} of ${n} disks match.`;
    empty.hidden = !!rows.length;
    empty.innerHTML = rows.length ? '' : n
      ? `<ard-empty icon="disk" text="No disks match." hint="Change the search or the filters to see more."></ard-empty>`
      : `<ard-empty icon="disk" text="Your library is empty. Drag Amiga disk images (ADF) here, or use Add disks…"
          hint="Lots of disks? Copy them onto the SD card on your computer (into amiga/images), put the card in the drive and click Rescan storage."
          action="Add disks…" action-tip="Choose Amiga disk images on this computer to add."></ard-empty>`;
    this.drawSelection();
  }

  drawIcons(rows) {
    const keep = new Set(rows.map(r => r.id));
    for (const id of [...this.iconSel]) if (!keep.has(id)) this.iconSel.delete(id);
    this.$('.icon-grid').innerHTML = rows.map(d => `<button type="button" class="disk-icon" role="option" data-id="${esc(d.id)}"
        aria-selected="${this.iconSel.has(d.id)}" data-tip="${esc(`${d.name}${d.title ? ` (${d.title})` : ''}: click to select, double-click to open.`)}">
        ${icon(d.inserted ? 'floppy' : 'disk', 'icon big')}<span>${esc(d.name)}</span>${d.missing ? '<span class="badge warn">missing</span>' : ''}</button>`).join('');
  }

  iconClick(e) {
    const b = e.target.closest('[data-id]');
    if (!b) return;
    const id = b.dataset.id;
    if (e.ctrlKey || e.metaKey) this.iconSel.has(id) ? this.iconSel.delete(id) : this.iconSel.add(id);
    else { this.iconSel.clear(); this.iconSel.add(id); }
    for (const x of this.$('.icon-grid').querySelectorAll('[data-id]')) x.setAttribute('aria-selected', String(this.iconSel.has(x.dataset.id)));
    this.drawSelection();
  }

  selected() {
    if (this.filters.view === 'list') return this.$('.disks').selected;
    return this.disks.filter(d => this.iconSel.has(d.id));
  }

  drawSelection() {
    const sel = this.selected();
    const bar = this.$('.sel-bar');
    bar.hidden = !sel.length;
    if (!sel.length) return;
    this.$('.sel-count').textContent = `${sel.length} ${sel.length === 1 ? 'disk' : 'disks'} selected.`;
    const sys = sel.some(d => d.system);
    const btn = a => bar.querySelector(`[data-act="${a}"]`);
    for (const [a, why] of [['tosd', 'Built-in disks can\'t be moved.'], ['toint', 'Built-in disks can\'t be moved.'], ['delete', 'Built-in disks can\'t be deleted.'], ['rw', 'Built-in disks are always write-protected.']]) {
      btn(a).disabled = sys;
      btn(a).setAttribute('why', why);
    }
    btn('tosd').hidden = sel.every(d => d.location === 'sd');
    btn('toint').hidden = sel.every(d => d.location === 'internal');
    btn('ro').hidden = sel.every(d => d.readOnly);
    btn('rw').hidden = sel.every(d => !d.readOnly);
    btn('make').disabled = sel.length > 10;
    btn('make').setAttribute('why', 'A collection holds at most 10 disks.');
  }

  // ---------------------------------------------------------------- selection actions
  async act(a, b) {
    const sel = this.selected();
    if (!sel.length) return;
    if (a === 'addto') return this.addToCollection(sel);
    if (a === 'make') return this.makeCollection(sel);
    if (a === 'download') return this.download(sel);
    if (a === 'delete') return this.remove(sel);
    b.busy = true;
    try {
      if (a === 'ro' || a === 'rw') {
        let ok = 0;
        for (const d of sel) {
          try { await this.api.patch(`/api/disks/${encodeURIComponent(d.id)}`, { readOnly: a === 'ro' }); ok++; } catch (e) { toast(`${d.name}: ${e.message}`, { level: 'error' }); }
        }
        if (ok) toast(a === 'ro' ? `${ok} ${ok === 1 ? 'disk is' : 'disks are'} write-protected.` : `The Amiga can write to ${ok} ${ok === 1 ? 'disk' : 'disks'} again.`);
      } else if (a === 'tosd' || a === 'toint') {
        const to = a === 'tosd' ? 'sd' : 'internal';
        let queued = 0;
        for (const d of sel.filter(x => x.location !== to)) {
          try { await this.api.post(`/api/disks/${encodeURIComponent(d.id)}/move`, { to }); queued++; } catch (e) { toast(`${d.name}: ${e.message}`, { level: 'error' }); }
        }
        if (queued) toast(`Moving ${queued} ${queued === 1 ? 'disk' : 'disks'} to ${to === 'sd' ? 'the SD card' : 'the drive\'s memory'}…`);
      }
    } finally {
      b.busy = false;
      this.load();
    }
  }

  async addToCollection(sel) {
    const id = await pickCollection(this.colls);
    if (!id) return;
    const c = this.colls.find(x => x.id === id);
    const disks = [...c.disks, ...sel.map(d => d.id).filter(x => !c.disks.includes(x))];
    if (disks.length > 10) return toast(`${c.name} would have ${disks.length} disks: a collection holds at most 10.`, { level: 'error' });
    try {
      await this.api.patch(`/api/collections/${encodeURIComponent(id)}`, { disks });
      toast(`Added to ${c.name}.`);
    } catch (e) {
      toast(e.message, { level: 'error' });
    }
    this.load();
  }

  async makeCollection(sel) {
    const titles = [...new Set(sel.map(d => d.catalogue?.name || d.title).filter(Boolean))];
    const p = requester({
      title: 'Make a collection', ok: 'Make it', okTip: 'Make the collection with these disks, in this order.',
      html: `<label class="inline-field">Name <input type="text" class="c-name" maxlength="64" value="${esc(titles.length === 1 ? titles[0].replace(/,/g, ' ') : '')}"
          data-tip="The collection's name: shown in lists and used on the drive's console. No commas."></label>
        <ol class="p-disks">${sel.map(d => `<li>${esc(d.name)}</li>`).join('')}</ol>`,
    });
    const d = document.querySelector('dialog.requester:last-of-type');
    requestAnimationFrame(() => d.querySelector('.c-name').focus());
    if (!await p) return;
    const name = d.querySelector('.c-name').value.trim();
    const cat = sel.map(x => x.catalogue?.id).filter(Boolean);
    const body = { name, title: titles.length === 1 ? titles[0] : '', disks: sel.map(x => x.id) };
    if (cat.length === sel.length && new Set(cat).size === 1) body.catalogueId = cat[0];
    try {
      const c = await this.api.post('/api/collections', body);
      toast(`Made the collection ${c.name}.`);
    } catch (e) {
      toast(e.message, { level: 'error' });
    }
    this.load();
  }

  download(sel) {
    // One at a time: browsers allow a few downloads in a row from one click.
    sel.forEach((d, i) => setTimeout(() => {
      const a = document.createElement('a');  // tip-ok: never shown
      a.href = `/api/disks/${encodeURIComponent(d.id)}/image`;
      a.download = `${d.name}.adf`;
      document.body.append(a);
      a.click();
      a.remove();
    }, i * 1500));
  }

  async remove(sel) {
    const go = await requester({
      title: 'Delete disks', danger: true, ok: 'Delete', okTip: 'Move them to the Trashcan.', cancelTip: 'Keep them.',
      text: sel.length === 1 ? `Delete ${sel[0].name}? It goes to the Trashcan and can be put back until the Trashcan is emptied.`
        : `Delete ${sel.length} disks? They go to the Trashcan and can be put back until the Trashcan is emptied.`,
    });
    if (!go) return;
    let ok = 0;
    for (const d of sel) {
      try { await this.api.del(`/api/disks/${encodeURIComponent(d.id)}`); ok++; } catch (e) { toast(`${d.name}: ${e.message}`, { level: 'error' }); }
    }
    if (ok) toast(ok === 1 ? `${sel[0].name} is in the Trashcan.` : `${ok} disks are in the Trashcan.`);
    if (sel.some(d => d.id === this.detailId)) this.closeDetail();
    this.load();
  }

  // ---------------------------------------------------------------- adding disks
  addFiles(list) {
    if (!list.length) return;
    this.queue.add(list);
    this.$('.queue').hidden = false;
    this.$('.queue').scrollIntoView({ block: 'nearest' });
  }

  drawQueue() {
    if (!this.$) return;
    const q = this.queue, items = q.items;
    const box = this.$('.queue');
    box.hidden = !items.length;
    if (!items.length) return;
    const sending = items.filter(i => ['ready', 'uploading', 'saving', 'reading', 'checking'].includes(i.status) || i.status === 'done');
    const total = sending.reduce((s, i) => s + i.size, 0);
    const done = sending.reduce((s, i) => s + (i.status === 'done' ? i.size : i.status === 'uploading' || i.status === 'saving' ? i.sent : 0), 0);
    const bar = this.$('.q-total');
    const left = q.pending;
    bar.label = left ? `Adding ${left} ${left === 1 ? 'disk' : 'disks'}…` : 'Finished.';
    if (total) bar.update(done, total);
    this.$('.q-clear').disabled = !items.some(i => !['reading', 'checking', 'ready', 'uploading', 'saving'].includes(i.status));
    this.$('.q-clear').setAttribute('why', 'Nothing has finished yet.');
    this.$('.queue-rows').innerHTML = items.map(i => this.queueRow(i)).join('');
  }

  queueRow(i) {
    const st = STATUS[i.status] || i.status;
    const pct = i.status === 'uploading' && i.size ? Math.round(i.sent * 100 / i.size) : null;
    let speed = '';
    if (i.status === 'uploading' && i.sent && i.started) {
      const s = (performance.now() - i.started) / 1000, rate = i.sent / s;
      speed = ` · ${formatBytes(rate)}/s, ${Math.max(0, Math.round((i.size - i.sent) / rate))} s left`;
    }
    const t = UploadQueue.title(i);
    let what = '';
    if (i.status === 'done' && i.result) {
      const c = i.result.catalogue;
      what = c?.name ? `${esc(c.name)}${c.disk ? `, ${esc(diskOf(c.disk, c.of))}` : ''}` : esc(i.result.title || '');
    } else if (t) {
      what = `${esc(t.name)}${t.disk ? `, ${esc(diskOf(t.disk, t.of))}` : ''}`;
    } else if (i.matches.length > 1 && i.choice !== 'none') {
      what = `<label class="inline-field">This is <span class="select-wrap"><select class="q-pick" data-key="${i.key}" data-tip="The catalogue has this disk in several titles (a compilation). Choose which one this is.">
          <option value="">choose…</option>${i.matches.map((m, k) => `<option value="${k}">${esc(m.name)} (${esc(diskOf(m.disk, m.of))})</option>`).join('')}
          <option value="none">None of these</option></select></span></label>`;
    } else if (i.crc && catalogueOn() && ['ready', 'uploading', 'saving', 'done', 'duplicate'].includes(i.status)) {
      const guess = i.suggest?.base ? `looks like ${esc(i.suggest.base)}${i.suggest.n ? `, ${esc(diskOf(i.suggest.n, i.suggest.of))}` : ''}` : '';
      what = `<span class="muted">Not in the catalogue${guess ? `: ${guess}` : ''}.</span>`;
    }
    const canFind = catalogueOn() && i.crc && !['refused', 'failed', 'cancelled'].includes(i.status) && i.matches.length !== 1;
    const btns = [];
    if (['ready', 'reading', 'checking', 'uploading', 'saving'].includes(i.status)) btns.push(`<button type="button" class="btn" data-q="cancel" data-key="${i.key}" data-tip="Don't add this disk. One being sent stops.">Cancel</button>`);
    if (['failed', 'cancelled'].includes(i.status) && i.blob) btns.push(`<button type="button" class="btn" data-q="retry" data-key="${i.key}" data-tip="Try sending this disk again.">Retry</button>`);
    if (i.status === 'duplicate') btns.push(`<button type="button" class="btn" data-q="anyway" data-key="${i.key}" data-tip="Add it as another disk all the same (a second copy, for other saves, say).">Add anyway</button>`);
    if (canFind) btns.push(`<button type="button" class="btn" data-q="find" data-key="${i.key}" data-tip="Choose the title and disk number from the catalogue yourself.">What's this?</button>`);
    if (i.status === 'done' && i.result) btns.push(`<a class="btn" href="${href(`/library/${encodeURIComponent(i.result.id)}`)}" data-tip="Open the new disk's details.">Open</a>`);
    return `<li class="q-row" data-status="${esc(i.status)}">
      <span class="q-name">${icon('disk', 'icon small')} <span>${esc(i.name)}</span></span>
      <span class="q-meta muted">${i.size ? esc(formatBytes(i.size)) : ''}${i.volume ? ` · ${esc(i.volume)}` : ''}</span>
      <span class="q-status"><strong>${esc(st)}</strong>${pct !== null ? ` ${pct}%${esc(speed)}` : ''}${i.message ? ` <span>${esc(i.message)}</span>` : ''}
        ${i.status === 'refused' && /convert/i.test(i.message) ? `<span class="muted" data-tip="${esc(CONVERT_TIP)}">(how?)</span>` : ''}</span>
      <span class="q-what">${what}</span>
      ${pct !== null ? `<span class="q-bar"><i style="--pct:${pct / 100}"></i></span>` : ''}
      <span class="q-btns">${btns.join('')}</span></li>`;
  }

  async queueAction(e) {
    const b = e.target.closest('[data-q]');
    if (!b) return;
    const it = this.queue.items.find(i => String(i.key) === b.dataset.key);
    if (!it) return;
    if (b.dataset.q === 'cancel') this.queue.cancel(it);
    else if (b.dataset.q === 'retry') this.queue.retry(it);
    else if (b.dataset.q === 'anyway') this.queue.addAnyway(it);
    else if (b.dataset.q === 'find') {
      const text = it.suggest?.base || it.volume || '';
      const t = await chooseTitle({ text, disk: it.suggest?.n || 1, of: it.suggest?.of || 0 });
      if (t) {
        try { await this.queue.choose(it, t); } catch (err) { toast(err.message, { level: 'error' }); }
      }
    }
  }

  async queueChoice(e) {
    const s = e.target.closest('select.q-pick');
    if (!s || s.value === '') return;
    const it = this.queue.items.find(i => String(i.key) === s.dataset.key);
    if (!it) return;
    try { await this.queue.choose(it, s.value === 'none' ? 'none' : it.matches[Number(s.value)]); } catch (err) { toast(err.message, { level: 'error' }); }
  }

  async queueFinished(items) {
    const added = items.filter(i => i.result).map(i => ({
      id: i.result.id, name: i.result.name, suggest: i.result.suggest || i.suggest,
      catalogue: i.result.catalogue?.id ? i.result.catalogue : null,
    }));
    this.load();
    if (!added.length) return;
    toast(added.length === 1 ? `${added[0].name} is in the library.` : `${added.length} disks are in the library.`);
    if (await offerCollections(added)) this.load();
  }

  // ---------------------------------------------------------------- blank disks
  async newBlank() {
    const p = requester({
      title: 'New blank disk', ok: 'Make it', okTip: 'Make the empty disk and add it to the library.',
      html: `<p class="muted">An empty, formatted disk: handy for game saves.</p>
        <label class="inline-field">Name <input type="text" class="b-name" maxlength="64" value="Saves"
          data-tip="The disk's name in the library (and its file name)."></label>
        <label class="inline-field">Volume name <input type="text" class="b-vol" maxlength="30" placeholder="the same as the name"
          data-tip="The name the Amiga shows for the disk: up to 30 letters, no ':' or '/'. Leave it empty to use the disk's name."></label>
        <span class="inline-field">File system <ard-cycle class="b-fs" label="File system" tip="How the disk is formatted."></ard-cycle></span>
        <span class="inline-field">Size <ard-cycle class="b-hd" label="Size" tip="Double density (880 KB) suits every Amiga; high density (1.76 MB) needs an HD drive."></ard-cycle></span>
        <span class="inline-field">Save to <ard-cycle class="b-where" label="Save to" tip="Where the new disk is kept."></ard-cycle></span>`,
    });
    const d = document.querySelector('dialog.requester:last-of-type');
    d.querySelector('.b-fs').options = FS;
    d.querySelector('.b-hd').options = [{ value: 'dd', label: 'DD (880 KB)', tip: 'The usual size.' }, { value: 'hd', label: 'HD (1.76 MB)', tip: 'Needs an HD drive.' }];
    d.querySelector('.b-where').options = TARGETS;
    requestAnimationFrame(() => d.querySelector('.b-name').select());
    if (!await p) return;
    const body = {
      name: d.querySelector('.b-name').value.trim(), volume: d.querySelector('.b-vol').value.trim(),
      fs: d.querySelector('.b-fs').value, hd: d.querySelector('.b-hd').value === 'hd', location: d.querySelector('.b-where').value,
    };
    const b = this.$('.blank');
    b.busy = true;
    try {
      const r = await this.api.post('/api/disks/blank', body, { timeout: 60000 });
      toast(`${r.name} is in the library: an empty ${r.dos} disk called ${r.volume}.`);
      await this.load();
      this.open(r.id);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  // ---------------------------------------------------------------- rescan
  async rescan() {
    const b = this.$('.rescan');
    b.busy = true;
    try {
      const s = await this.api.post('/api/storage/rescan', {});
      this.scanId = s.id;
      this.drawRescan(s);
    } catch (e) {
      b.busy = false;
      toast(e.message, { level: 'error' });
    }
  }

  onJob(m) {
    if (m.kind === 'rescan') {
      if (m.state === 'running') this.drawRescan({ state: 'running', done: m.done, total: m.total, message: m.msg });
      else this.api.get('/api/storage/rescan').then(s => this.drawRescan(s)).catch(e => toast(e.message, { level: 'error' }));
    } else if (m.kind === 'move' && m.state !== 'queued' && m.state !== 'running') {
      if (m.state === 'failed') toast(`${m.name}: ${m.msg}`, { level: 'error' });
      this.load();
    }
  }

  drawRescan(s) {
    const box = this.$('.rescan-box');
    box.hidden = false;
    const b = this.$('.rescan');
    if (s.state === 'running') {
      b.busy = true;
      if (!box.querySelector('ard-progress')) {
        box.innerHTML = `<h2>Rescan storage</h2><ard-progress label="Looking for disk images…"></ard-progress>
          <div class="btn-row"><ard-button class="r-stop" tip="Stop looking. What was found so far is shown.">Stop</ard-button></div>`;
      }
      const bar = box.querySelector('ard-progress');
      bar.label = s.message || 'Looking for disk images…';
      if (s.total) bar.update(s.done, s.total);
      return;
    }
    b.busy = false;
    const r = s.report;
    if (!r) { box.hidden = true; return; }
    this.scan = r;
    const imgs = r.found.filter(f => f.image && f.readable);
    const other = r.found.filter(f => !f.image || !f.readable);
    const where = loc => (loc === 'sd' ? 'on the SD card' : 'in the drive\'s memory');
    const counts = ['sd', 'internal'].map(l => [l, imgs.filter(f => f.location === l).length]).filter(x => x[1]);
    const head = imgs.length
      ? `Found ${counts.map(([l, n]) => `${n} new disk ${n === 1 ? 'image' : 'images'} ${where(l)}`).join(' and ')}${r.cancelled ? ' (stopped early)' : ''}.`
      : `No new disk images${r.sd ? '' : ' (the SD card isn\'t in, so it wasn\'t searched)'}.`;
    box.innerHTML = `<h2>Rescan storage</h2><p>${esc(head)}</p>
      ${imgs.length ? `<div class="btn-row"><ard-button class="r-all" tip="Tick every file in the list.">Select all</ard-button>
          <ard-button class="r-none" tip="Untick every file in the list.">Select none</ard-button></div>
        <div class="set-list found-list">${imgs.map((f, k) => `<label class="pick-row"><input type="checkbox" class="r-f" value="${k}" ${f.sameAs ? '' : 'checked'}
            data-tip="Tick to add this file to the library.">
            ${icon('disk', 'icon small')} <span>${esc(baseName(f.path))}${f.catalogue.length === 1 ? ` <span class="muted">${esc(f.catalogue[0].name)}, ${esc(diskOf(f.catalogue[0].disk, f.catalogue[0].of))}</span>` : ''}</span>
            <span class="muted">${esc(f.volume)}${f.sameAs ? ` · the same as ${esc(f.sameAs.name)}` : ''}</span></label>`).join('')}</div>
        <div class="btn-row"><ard-button class="r-import" icon="disk" tip="Add the ticked files to the library. They stay where they are.">Import</ard-button></div>` : ''}
      ${other.length ? `<details><summary data-tip="Files that end in .adf but aren't the size of a disk image.">${other.length} other ${other.length === 1 ? 'file' : 'files'}</summary>
        <ul>${other.map(f => `<li>${esc(f.path)}: ${f.readable ? `${esc(formatBytes(f.bytes))}, not the size of a disk image` : 'couldn\'t be read'}</li>`).join('')}</ul></details>` : ''}
      ${r.missing.length ? `<div class="r-missing"><p>${r.missing.length} ${r.missing.length === 1 ? 'disk is' : 'disks are'} missing: ${r.missing.length === 1 ? 'its file has' : 'their files have'} gone.</p>
        <ul class="missing-list">${r.missing.map(m => `<li>${esc(m.name)} <span class="muted">${esc(m.path)}</span></li>`).join('')}</ul>
        <div class="btn-row"><ard-button class="r-forget" danger tip="Take the missing disks out of the library. Collections that use them lose them.">Remove from library</ard-button>
          <ard-button class="r-leave" tip="Keep them: they come back when their files do (an SD card put back in, say).">Leave them</ard-button></div></div>` : ''}
      <div class="btn-row"><ard-button class="r-close" tip="Close these results.">Close</ard-button></div>`;
  }

  async rescanAction(e) {
    const b = e.target.closest('ard-button');
    if (!b) return;
    const box = this.$('.rescan-box');
    const r = this.scan;
    if (b.classList.contains('r-stop')) return this.api.post('/api/storage/rescan/cancel', {}).catch(() => {});
    if (b.classList.contains('r-close')) { box.hidden = true; box.innerHTML = ''; return; }
    if (b.classList.contains('r-leave')) { box.querySelector('.r-missing')?.remove(); return; }
    if (b.classList.contains('r-all') || b.classList.contains('r-none'))
      for (const c of box.querySelectorAll('.r-f')) c.checked = b.classList.contains('r-all');
    if (b.classList.contains('r-import')) {
      const imgs = r.found.filter(f => f.image && f.readable);
      const pick = [...box.querySelectorAll('.r-f:checked')].map(c => imgs[Number(c.value)]);
      if (!pick.length) return toast('Tick the files to add first.', { level: 'error' });
      b.busy = true;
      try {
        const res = await this.api.post('/api/disks/import', { paths: pick.map(f => f.path) }, { timeout: 60000 });
        toast(res.message, { level: res.failed.length ? 'error' : 'info' });
        for (const f of res.failed) toast(`${baseName(f.path)}: ${f.message}`, { level: 'error' });
        const added = res.added.map(a => {
          const f = pick.find(x => x.path === a.path);
          const c = f?.catalogue.length === 1 ? f.catalogue[0] : null;
          return { id: a.id, name: a.name, suggest: f?.suggest, catalogue: c };
        });
        box.hidden = true;
        await this.load();
        if (await offerCollections(added)) this.load();
      } catch (err) {
        toast(err.message, { level: 'error' });
      } finally {
        b.busy = false;
      }
    }
    if (b.classList.contains('r-forget')) {
      if (!await requester({ title: 'Remove missing disks', danger: true, ok: 'Remove', okTip: 'Take them out of the library for good.',
        cancelTip: 'Keep them in the library.',
        text: `Take ${r.missing.length} missing ${r.missing.length === 1 ? 'disk' : 'disks'} out of the library for good? Collections that use them lose them. Their files are already gone.` })) return;
      b.busy = true;
      let ok = 0;
      for (const m of r.missing) {
        try { await this.api.del(`/api/disks/${encodeURIComponent(m.id)}?permanent=1`); ok++; } catch (err) { toast(`${m.name}: ${err.message}`, { level: 'error' }); }
      }
      toast(`Removed ${ok} ${ok === 1 ? 'disk' : 'disks'} from the library.`);
      box.querySelector('.r-missing')?.remove();
      this.load();
    }
  }

  // ---------------------------------------------------------------- the detail panel
  closeDetail() {
    this.detailId = null;
    this.$('.detail').hidden = true;
    this.$('.lib-layout').classList.remove('open');
  }

  async open(id, { quiet = false } = {}) {
    let d;
    try {
      d = await this.api.get(`/api/disks/${encodeURIComponent(id)}`);
    } catch (e) {
      if (!quiet) toast(e.message, { level: 'error' });
      if (quiet) this.closeDetail();
      return;
    }
    if (d.trashed) { if (!quiet) toast(`${d.name} is in the Trashcan.`); this.closeDetail(); return; }
    const reopen = this.detailId === id && quiet;
    const box = this.$('.detail');
    // A refresh (the library changed) redraws only when this disk did, and never under typing.
    if (reopen && (JSON.stringify(d) === JSON.stringify(this.detail) || box.contains(document.activeElement) && document.activeElement.matches('input, textarea'))) {
      this.detail = d;
      return;
    }
    const dirOpen = reopen && box.querySelector('.d-dir')?.open;
    this.detailId = id;
    this.detail = d;
    box.hidden = false;
    this.$('.lib-layout').classList.add('open');
    const c = d.catalogue;
    const ph = (v, fb) => (v ? '' : fb ? `placeholder="${esc(fb)}"` : '');
    box.innerHTML = `
      <div class="detail-head"><h2>${icon(d.inserted ? 'floppy' : 'disk')} <span>${esc(d.name)}</span></h2>
        <button type="button" class="btn d-close" data-tip="Close the details." aria-label="Close">×</button></div>
      ${d.missing ? '<p class="note">The disk\'s file isn\'t there. Is the SD card in?</p>' : ''}
      <div class="art" hidden><img alt="" loading="lazy"></div>
      <div class="d-fields">
        <label class="inline-field">Name <input type="text" data-f="name" maxlength="64" value="${esc(d.name)}" data-tip="The disk's name in lists. No commas."></label>
        <label class="inline-field">Title <input type="text" data-f="title" maxlength="128" value="${esc(d.title)}" ${ph(d.title, c?.name)} data-tip="The software on the disk. Empty: the catalogue's title is shown."></label>
        <label class="inline-field">Publisher <input type="text" data-f="publisher" maxlength="128" value="${esc(d.publisher)}" ${ph(d.publisher, c?.publisher)} data-tip="Who published it."></label>
        <label class="inline-field">Year <input type="number" data-f="year" min="1970" max="2100" value="${d.year ?? ''}" ${ph(d.year, c?.year)} data-tip="The year it came out."></label>
        <div class="inline-field">Keywords <span class="chips">${(d.keywords || []).map((k, i) => `<span class="chip-kw">${esc(k)}<button type="button" class="kw-x" data-k="${i}" data-tip="Remove the keyword ${esc(k)}." aria-label="Remove ${esc(k)}">×</button></span>`).join('')}
          <input type="text" class="kw-add" maxlength="32" placeholder="add…" data-tip="Type a keyword and press Enter: words that help you find the disk."></span></div>
        <label class="inline-field">Notes <textarea data-f="notes" maxlength="2000" data-tip="Anything worth remembering about this disk.">${esc(d.notes)}</textarea></label>
        <span class="inline-field">Write-protected <ard-toggle class="d-ro" ${d.readOnly ? 'checked' : ''} ${d.system ? 'disabled' : ''}
          tip="${d.system ? 'Built-in disks are always write-protected.' : 'On: the Amiga can read the disk but not change it.'}"></ard-toggle></span>
      </div>
      ${catalogueOn() ? `<section class="d-cat"><h3>Catalogue</h3>${this.catalogueHtml(d)}</section>` : ''}
      <section><h3>File</h3><p class="d-where"><span class="badge" data-tip="${esc(LOC_TIP[d.location] || '')}">${esc(LOC[d.location] || '')}</span> <span class="muted">${esc(d.path)}</span></p>
        <p class="muted">${d.bytes ? `${esc(formatBytes(d.bytes))}, ${d.hd ? 'HD' : 'DD'}` : 'Size not known yet'}${d.volume ? ` · volume ${esc(d.volume)}` : ''}${d.dos ? ` · ${esc(d.dos)}` : ''}${d.crc32 ? ` · CRC32 ${esc(d.crc32)}` : ''}</p>
        ${d.system ? '' : `<div class="btn-row">${d.location !== 'sd' ? '<ard-button data-d="tosd" icon="sd" tip="Move the file to the SD card. It is checked before the original is deleted.">Move to SD card</ard-button>' : ''}
          ${d.location !== 'internal' ? '<ard-button data-d="toint" icon="drive" tip="Move the file into the drive\'s own memory.">Move to drive memory</ard-button>' : ''}</div>`}</section>
      <section><h3>Collections</h3>${d.collections.length ? `<ul class="d-colls">${d.collections.map(x => `<li><a href="${href(`/collections/${encodeURIComponent(x.id)}`)}" data-tip="Open the collection ${esc(x.name)}.">${esc(x.name)}</a></li>`).join('')}</ul>`
        : '<p class="muted">Not in a collection yet.</p>'}</section>
      <details class="d-dir"><summary data-tip="Show the files on the disk, as the Amiga sees them.">Files on the disk</summary><div class="dir-body muted">Opening…</div></details>
      <div class="btn-row d-actions">
        <ard-button data-d="insert" icon="floppy" tip="Put this disk in the drive now${d.collections.length ? ', with a collection it\'s in, or on its own' : ', on its own'}.">Insert now</ard-button>
        <ard-button data-d="download" icon="file" tip="Download the disk image to this computer${d.inserted ? ', with the Amiga\'s latest changes' : ''}.">Download</ard-button>
        <ard-button data-d="delete" icon="trashcan" danger ${d.system ? 'disabled why="Built-in disks can\'t be deleted."' : ''} tip="Move the disk to the Trashcan.">Delete</ard-button>
      </div>`;
    const dir = box.querySelector('.d-dir');
    dir.addEventListener('toggle', () => { if (dir.open) this.loadDir(id); });
    if (dirOpen) dir.open = true;
    if (c?.id && catalogueOn()) this.loadArt(c.id);
    if (!reopen) box.scrollIntoView({ block: 'nearest' });
  }

  catalogueHtml(d) {
    const c = d.catalogue;
    if (c?.name) {
      return `<p><strong>${esc(c.name)}</strong> <span class="muted">${esc([c.type, c.year, c.publisher].filter(Boolean).join(' · '))}</span></p>
        ${c.disk ? `<p>This is ${esc(diskOf(c.disk, c.of))}.</p>` : ''}<p class="d-link"></p>
        <div class="btn-row"><ard-button data-d="catchange" tip="Choose a different title or disk number from the catalogue.">Change…</ard-button>
          <ard-button data-d="catclear" tip="Unlink the disk from the catalogue. The drive won't link it again by itself.">Not this</ard-button></div>`;
    }
    if (c?.id) return `<p>Linked to catalogue ID ${esc(c.id)}, which this catalogue doesn't know.</p>
      <div class="btn-row"><ard-button data-d="catchange" tip="Choose the title from the catalogue.">Change…</ard-button></div>`;
    const cands = d.candidates || [];
    return `${cands.length ? `<p>The catalogue has this disk in ${cands.length === 1 ? 'one title' : `${cands.length} titles`}:</p>
        <div class="set-list">${cands.map((m, k) => `<button type="button" class="set-item" data-cand="${k}" data-tip="Link the disk to ${esc(m.name)}.">${esc(m.name)} <span class="muted">${esc(diskOf(m.disk, m.of))}</span></button>`).join('')}</div>`
      : `<p class="muted">${d.catalogueNone ? 'Not linked to the catalogue (you chose that).' : d.crc32 ? 'The catalogue doesn\'t know this disk. Cracked, trained and home-made disks often aren\'t in it.' : 'Being checked…'}</p>`}
      <div class="btn-row"><ard-button data-d="catchange" tip="Find the title in the catalogue and say which disk this is.">Choose a title…</ard-button></div>`;
  }

  async loadArt(id) {
    let e;
    try { e = await entry(id); } catch { return; }
    if (this.detail?.catalogue?.id !== id) return;
    const box = this.$('.detail');
    const link = box.querySelector('.d-link');
    if (link && e?.url) link.innerHTML = `<a href="${esc(e.url)}" target="_blank" rel="noopener noreferrer" data-tip="Read about it on Wikipedia (opens a new tab; needs the internet).">About it on Wikipedia</a>`;
    const url = artwork(e);
    const art = box.querySelector('.art');
    if (!url || !art) return;
    const img = art.querySelector('img');
    img.onload = () => { art.hidden = false; };
    img.onerror = () => { art.hidden = true; };
    img.alt = `${e.name}`;
    img.referrerPolicy = 'no-referrer';
    img.src = url;
  }

  async loadDir(id) {
    const body = this.$('.detail .dir-body');
    try {
      const r = await this.api.get(`/api/disks/${encodeURIComponent(id)}/dir`);
      if (!r.ok) { body.textContent = r.dos ? `An AmigaDOS (${r.dos}) disk, but its files can't be listed: ${r.error}.` : 'This disk has no AmigaDOS files (games often use their own format).'; return; }
      body.classList.remove('muted');
      body.innerHTML = `<p class="muted">${esc(r.volume)}, ${r.bitmapValid ? `${esc(formatBytes(r.freeBlocks * 512))} free` : 'free space unknown'}${r.fromDrive ? ', as in the drive now' : ''}</p>
        <ul class="dir-list">${r.entries.map(x => `<li>${icon(x.kind === 'dir' ? 'drawer' : 'file', 'icon small')} ${esc(x.name)}${x.kind === 'file' ? ` <span class="muted">${esc(formatBytes(x.size))}</span>` : ''}</li>`).join('') || '<li class="muted">No files.</li>'}</ul>`;
    } catch (e) {
      body.textContent = e.message;
    }
  }

  async save(fields) {
    const d = this.detail;
    if (!d) return;
    try {
      this.detail = await this.api.patch(`/api/disks/${encodeURIComponent(d.id)}`, fields);
      for (const k of Object.keys(fields)) {
        const el = this.$(`.detail [data-f="${k}"]`);
        el?.classList.add('saved-flash');
        setTimeout(() => el?.classList.remove('saved-flash'), 800);
      }
    } catch (e) {
      toast(e.message, { level: 'error' });
      this.open(d.id, { quiet: false });
    }
  }

  addKeyword(inp) {
    const d = this.detail, k = inp.value.replace(/,/g, ' ').trim();
    if (!d || !k) return;
    inp.value = '';
    if ((d.keywords || []).some(x => x.toLowerCase() === k.toLowerCase())) return;
    this.save({ keywords: [...(d.keywords || []), k] }).then(() => this.open(d.id));
  }

  detailChange(e) {
    if (e.target.classList.contains('kw-add')) return this.addKeyword(e.target);
    const f = e.target.dataset?.f;
    if (f) {
      let v = e.target.value;
      if (f === 'year') v = v === '' ? null : Number(v);
      else if (f === 'name') v = v.trim();
      return this.save({ [f]: v });
    }
    if (e.target.closest('.d-ro')) return this.save({ readOnly: e.target.closest('.d-ro').checked });
  }

  async detailClick(e) {
    const d = this.detail;
    if (!d) return;
    if (e.target.closest('.d-close')) return this.closeDetail();
    const kx = e.target.closest('.kw-x');
    if (kx) return this.save({ keywords: d.keywords.filter((_, i) => i !== Number(kx.dataset.k)) }).then(() => this.open(d.id));
    const cand = e.target.closest('[data-cand]');
    if (cand) {
      const m = d.candidates[Number(cand.dataset.cand)];
      return this.save({ catalogue: { id: m.id, disk: m.disk || 1, of: m.of || 0 } }).then(() => this.open(d.id));
    }
    const b = e.target.closest('ard-button[data-d]');
    if (!b) return;
    const a = b.dataset.d;
    if (a === 'catchange') {
      const t = await chooseTitle({ text: d.catalogue?.name || d.title || d.volume || d.name, disk: d.catalogue?.disk || 1 });
      if (t === 'none') await this.save({ catalogue: null });
      else if (t) await this.save({ catalogue: { id: t.id, disk: t.disk, of: t.of } });
      return this.open(d.id);
    }
    if (a === 'catclear') { await this.save({ catalogue: null }); return this.open(d.id); }
    if (a === 'download') return this.download([d]);
    if (a === 'delete') return this.remove([d]);
    if (a === 'tosd' || a === 'toint') {
      b.busy = true;
      try {
        const to = a === 'tosd' ? 'sd' : 'internal';
        await this.api.post(`/api/disks/${encodeURIComponent(d.id)}/move`, { to });
        toast(`Moving ${d.name} to ${to === 'sd' ? 'the SD card' : 'the drive\'s memory'}…`);
      } catch (err) {
        toast(err.message, { level: 'error' });
      } finally {
        b.busy = false;
      }
      return;
    }
    if (a === 'insert') return this.insert(d, b);
  }

  async insert(d, b) {
    let path = `/api/disks/${encodeURIComponent(d.id)}/insert`, body = {};
    if (d.collections.length) {
      let choice = null;
      const p = requester({
        title: 'Insert now', ok: 'Close', okTip: 'Close this and change nothing.', cancel: null,
        html: `<p>Put ${esc(d.name)} in the drive:</p><div class="set-list">
          ${d.collections.map(c => `<button type="button" class="set-item" data-c="${esc(c.id)}" data-tip="Insert the collection ${esc(c.name)}, at this disk, so the drive's button and the Amiga can change to its other disks.">${icon('drawer', 'icon small')} <span>with ${esc(c.name)}</span></button>`).join('')}
          <button type="button" class="set-item" data-c="" data-tip="Insert just this disk, on its own.">${icon('disk', 'icon small')} <span>on its own</span></button></div>`,
      });
      const dlg = document.querySelector('dialog.requester:last-of-type');
      dlg.querySelector('.set-list').addEventListener('click', e => { const x = e.target.closest('[data-c]'); if (x) { choice = x.dataset.c; dlg.close(); } });
      await p;
      if (choice === null) return;
      if (choice) {
        const coll = this.colls.find(c => c.id === choice);
        path = `/api/collections/${encodeURIComponent(choice)}/insert`;
        body = { disk: (coll?.disks.indexOf(d.id) ?? 0) + 1 };
      }
    }
    b.busy = true;
    try {
      toast((await this.api.post(path, body)).message);
      navigate('/drive');
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }
}

