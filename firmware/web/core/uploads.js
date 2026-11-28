// uploads.js - the upload queue behind the Library page (docs/WEB_UI.md): files, folders, .adz
// and .zip in; each disk image checked in the browser (size, CRC32, the volume name, a duplicate
// in the library, the catalogue), then sent to the drive one at a time with progress, and the
// finished ones grouped into proposed collections.
//
//   const q = new UploadQueue();
//   q.addEventListener('change', () => draw(q.items));
//   q.addEventListener('finished', e => offerCollections(e.detail.items));
//   q.add([{file, path}]);       // from a drop (ard-dropzone) or a file input
import { get, patch, upload, ApiError } from './api.js';
import { crc32, crcHex } from './crc32.js';
import { lookup, catalogueOn } from './catalogue.js';
import { parseDiskName, stemOf } from './diskname.js';
import { fold } from './fold.js';
import { gunzip, readZip, ZipError } from './zip.js';

export const DD = 901120, HD = 1802240;
const UNSUPPORTED = /\.(dms|ipf|hdf|lha|lzh|lzx|exe|warp|scp|raw|img|st|dsk)$/i;
export const CONVERT_TIP = 'Convert it to an ADF first: an emulator\'s disk tools, or a free DMS or IPF converter, can do that.';

/** The volume name in an ADF's root block (block 880 on DD, 1760 on HD): "" for none. */
export function volumeName(bytes) {
  if (bytes.length !== DD && bytes.length !== HD) return '';
  const r = bytes.length / 2;
  const be = o => ((bytes[r + o] << 24) | (bytes[r + o + 1] << 16) | (bytes[r + o + 2] << 8) | bytes[r + o + 3]) >>> 0;
  if (be(0) !== 2 || be(508) !== 1) return '';  // a header block, of the root type
  const n = bytes[r + 0x1B0];
  if (!n || n > 30) return '';
  let s = '';
  for (let i = 0; i < n; i++) s += String.fromCharCode(bytes[r + 0x1B1 + i]);  // Latin-1
  return s;
}

let nextKey = 1;

export class UploadQueue extends EventTarget {
  constructor() {
    super();
    this.items = [];
    this.target = 'auto';   // where new disks go: auto, internal, sd
    this.running = false;
    this._batch = [];       // items finished since the queue last went idle
  }

  get pending() { return this.items.filter(i => ['reading', 'checking', 'ready', 'uploading', 'saving'].includes(i.status)).length; }
  get busy() { return this.pending > 0; }

  _changed() { this.dispatchEvent(new Event('change')); }

  /** [{file, path}] from a drop, a folder or the file picker. */
  async add(list) {
    for (const { file, path } of list) {
      const name = path || file.name;
      if (/\.zip$/i.test(name)) await this._unzip(file, name);
      else this._item(name, file);
    }
    this._changed();
    this._prepareAll();
  }

  _item(name, blob, extra = {}) {
    const it = {
      key: nextKey++, name, fileName: name.replace(/^.*[\\/]/, ''), blob, size: blob ? blob.size : 0,
      status: 'reading', message: '', crc: '', volume: '', dup: null, addAnyway: false,
      matches: [], choice: null, suggest: parseDiskName(stemOf(name)), sent: 0, result: null, ...extra,
    };
    this.items.push(it);
    return it;
  }

  async _unzip(file, name) {
    let entries;
    try {
      entries = await readZip(file);
    } catch (e) {
      this._item(name, file, { status: 'refused', message: e instanceof ZipError ? e.message : 'This zip file couldn\'t be read.' });
      return;
    }
    let found = 0;
    for (const en of entries) {
      const inner = `${name}/${en.name}`;
      if (/\.(adf|adz|adf\.gz)$/i.test(en.name)) {
        found++;
        this._item(inner, null, { size: en.size, zipEntry: en });
      } else if (UNSUPPORTED.test(en.name)) {
        found++;
        this._item(inner, null, { size: en.size, zipEntry: en, status: 'reading' });
      }
    }
    if (!found) this._item(name, file, { status: 'refused', message: 'There are no Amiga disk images (ADF) in this zip file.' });
  }

  async _prepareAll() {
    if (this._preparing) return;
    this._preparing = true;
    try {
      for (let it; (it = this.items.find(i => i.status === 'reading'));) await this._prepare(it);
    } finally {
      this._preparing = false;
    }
    this.start();
  }

  // Unpacks, checks the size, CRC32, volume name, a duplicate, the catalogue.
  async _prepare(it) {
    const fail = (status, message) => { it.status = status; it.message = message; this._changed(); };
    try {
      let bytes;
      const inner = it.fileName;
      if (it.zipEntry && !UNSUPPORTED.test(inner)) {
        bytes = await it.zipEntry.read();
        if (/\.(adz|adf\.gz)$/i.test(inner)) bytes = await gunzip(new Blob([bytes]));
      } else if (/\.(adz|adf\.gz)$/i.test(inner)) {
        bytes = await gunzip(it.blob);
      } else if (/\.ipf$/i.test(inner)) {
        // IPF can't be used, but the catalogue may know the file as it is.
        const raw = it.zipEntry ? await it.zipEntry.read() : new Uint8Array(await it.blob.arrayBuffer());
        const m = await lookup(crcHex(crc32(raw))).catch(() => []);
        const t = m.length === 1 ? m[0] : null;
        return fail('refused', t ? `This is ${t.name}${t.disk ? `, disk ${t.disk}${t.of ? ` of ${t.of}` : ''}` : ''}, but IPF files aren't supported yet. Convert it to ADF first.`
          : 'This kind of file isn\'t supported yet. Convert it to ADF first.');
      } else if (UNSUPPORTED.test(inner)) {
        return fail('refused', 'This kind of file isn\'t supported yet. Convert it to ADF first.');
      } else if (!/\.adf$/i.test(inner)) {
        return fail('refused', 'Not an Amiga disk image (880 KB or 1.76 MB).');
      } else {
        if (it.size !== DD && it.size !== HD) return fail('refused', 'Not an Amiga disk image (880 KB or 1.76 MB).');
        bytes = new Uint8Array(await it.blob.arrayBuffer());
      }
      if (bytes.length !== DD && bytes.length !== HD) return fail('refused', 'Not an Amiga disk image (880 KB or 1.76 MB).');
      it.fileName = inner.replace(/\.(adz|adf\.gz)$/i, '.adf');
      if (!it.blob || it.zipEntry || /\.(adz|gz)$/i.test(inner)) it.blob = new Blob([bytes]);
      it.size = bytes.length;
      it.hd = bytes.length === HD;
      it.crc = crcHex(crc32(bytes));
      it.volume = volumeName(bytes);
      bytes = null;
      it.status = 'checking';
      this._changed();
      const [dups, matches] = await Promise.all([
        get(`/api/disks?crc32=${it.crc}&bytes=${it.size}`).catch(() => ({ disks: [] })),
        lookup(it.crc).catch(() => []),
      ]);
      it.matches = matches;
      const d = dups.disks?.[0];
      if (d) {
        it.dup = { id: d.id, name: d.name };
        return fail('duplicate', `Already in your library as ${d.name}.`);
      }
      it.status = 'ready';
      this._changed();
    } catch (e) {
      fail('refused', e instanceof ZipError ? e.message : 'This file couldn\'t be read.');
    }
  }

  /** The catalogue title this item is: the user's choice, else the only match. */
  static title(it) {
    if (it.choice === 'none') return null;
    return it.choice || (it.matches.length === 1 ? it.matches[0] : null);
  }

  // Uploads the ready items, one at a time (the drive keeps a worker free for the page).
  async start() {
    if (this.running) return;
    this.running = true;
    try {
      for (let it; (it = this.items.find(i => i.status === 'ready'));) await this._send(it);
    } finally {
      this.running = false;
    }
    if (!this.busy && this._batch.length) {
      const items = this._batch.splice(0);
      this.dispatchEvent(new CustomEvent('finished', { detail: { items } }));
    }
  }

  async _send(it) {
    const p = new URLSearchParams({ name: it.fileName, location: this.target });
    const t = UploadQueue.title(it);
    if (t) {
      p.set('catalogueId', t.id);
      p.set('catalogueDisk', t.disk || 1);
      p.set('catalogueOf', t.of || 0);
    }
    if (it.addAnyway) p.set('allowDuplicate', '1');
    it.status = 'uploading';
    it.sent = 0;
    it.started = performance.now();
    it.ctl = new AbortController();
    this._changed();
    try {
      it.result = await upload(`/api/disks/upload?${p}`, it.blob, {
        signal: it.ctl.signal,
        onProgress: (sent, total) => {
          it.sent = sent;
          if (sent >= total) it.status = 'saving';
          this._changed();
        },
      });
      it.status = 'done';
      it.message = it.result.collectionError || '';
      it.blob = null;  // free the memory
      this._batch.push(it);
    } catch (e) {
      if (e instanceof ApiError && e.code === 'duplicate') {
        it.dup = e.detail;
        it.status = 'duplicate';
        it.message = e.message;
      } else if (e instanceof ApiError && e.code === 'aborted') {
        it.status = 'cancelled';
        it.message = 'Stopped.';
      } else {
        it.status = 'failed';
        it.message = e.message;
      }
    }
    it.ctl = null;
    this._changed();
  }

  cancel(it) {
    if (it.status === 'uploading' || it.status === 'saving') it.ctl?.abort();
    else if (['ready', 'reading', 'checking', 'duplicate'].includes(it.status)) { it.status = 'cancelled'; it.message = 'Not sent.'; this._changed(); }
  }
  retry(it) {
    if (!['failed', 'cancelled'].includes(it.status) || !it.blob) return;
    it.status = it.crc ? 'ready' : 'reading';
    it.message = '';
    this._changed();
    this._prepareAll();
  }
  addAnyway(it) {
    if (it.status !== 'duplicate') return;
    it.addAnyway = true;
    it.status = 'ready';
    it.message = '';
    this._changed();
    this.start();
  }
  /** The user's catalogue choice: a match ({id, name, disk, of}), or 'none'. After the upload, the
   *  disk's link is changed on the drive. */
  async choose(it, choice) {
    it.choice = choice;
    this._changed();
    if (it.status === 'done' && it.result) {
      const link = choice === 'none' ? null : { id: choice.id, disk: choice.disk || 1, of: choice.of || 0 };
      it.result = await patch(`/api/disks/${encodeURIComponent(it.result.id)}`, { catalogue: link });
      this._changed();
    }
  }
  /** Takes the finished rows (sent, refused, skipped, failed) off the list. */
  clearFinished() {
    this.items = this.items.filter(i => ['reading', 'checking', 'ready', 'uploading', 'saving'].includes(i.status));
    this._changed();
  }
}

// ------------------------------------------------------------------ collections from uploads
/** A valid collection name: no commas or control characters, at most 64 characters. */
export function cleanCollName(s) {
  return String(s ?? '').replace(/[\x00-\x1F\x7F,]/g, ' ').replace(/\s+/g, ' ').trim().slice(0, 64).trim();
}

/** taken: a Set of lower-case names in use. "Lemmings", "Lemmings (2)", ... */
export function uniqueName(base, taken) {
  const b = cleanCollName(base) || 'Collection';
  for (let n = 1; n < 1000; n++) {
    const name = n === 1 ? b : `${b.slice(0, 58)} (${n})`;
    if (!taken.has(name.toLowerCase())) { taken.add(name.toLowerCase()); return name; }
  }
  return b;
}

/**
 * Proposed collections for newly added disks. disks: [{id, name, catalogue: {id, name, disk, of} | null,
 * suggest: {base, n, of}}]. The catalogue title groups first (named after it, disks in disk order,
 * carrying catalogueId, with the library's other disks of that title added); then the file names'
 * base where it says "of N" or several share it. library: every disk in the library (for the
 * catalogue fill), collections: the existing ones (for unique names).
 *   -> {groups: [{name, title, catalogueId, disks: [{id, name, n, existing}], of, missing: [n]}], singles: [disk]}
 */
export function proposeCollections(disks, { library = [], collections = [] } = {}) {
  const taken = new Set(collections.map(c => c.name.toLowerCase()));
  const groups = new Map();
  for (const d of disks) {
    const cat = d.catalogue?.id ? d.catalogue : null;
    const key = cat ? `c:${cat.id}` : `n:${fold(d.suggest?.base || d.name)}`;
    if (!groups.has(key)) groups.set(key, { key, cat, base: d.suggest?.base || d.name, of: 0, disks: [] });
    const g = groups.get(key);
    const n = (cat ? cat.disk : d.suggest?.n) || 0;
    g.of = Math.max(g.of, (cat ? cat.of : d.suggest?.of) || 0);
    if (cat && !g.title) g.title = cat.name;
    g.disks.push({ id: d.id, name: d.name, n, existing: false });
  }
  const out = [], singles = [];
  for (const g of groups.values()) {
    if (!g.cat && g.of <= 1 && g.disks.length < 2) { singles.push(disks.find(d => d.id === g.disks[0].id)); continue; }
    if (g.cat) {  // the library's other disks of this title
      for (const d of library)
        if (d.catalogue?.id === g.cat.id && !g.disks.some(x => x.id === d.id))
          g.disks.push({ id: d.id, name: d.name, n: d.catalogue.disk || 0, existing: true });
    }
    // One disk per number: the first; then by number (unknown last), then name.
    g.disks.sort((a, b) => (a.n || 99) - (b.n || 99) || a.name.localeCompare(b.name, undefined, { numeric: true }));
    const seen = new Set();
    g.disks = g.disks.filter(x => !x.n || !seen.has(x.n) && seen.add(x.n)).slice(0, 10);
    const have = new Set(g.disks.map(x => x.n));
    const missing = [];
    for (let n = 1; n <= g.of; n++) if (!have.has(n)) missing.push(n);
    const title = g.cat ? g.cat.name : g.base;
    out.push({ name: uniqueName(title, taken), title, catalogueId: g.cat?.id || null, of: g.of, missing, disks: g.disks });
  }
  return { groups: out, singles };
}

/** "You have disks 1, 2 and 4 of 4. Disk 3 isn't in your library yet." */
export function missingText(g) {
  if (!g.missing.length || !g.of) return '';
  const list = a => (a.length === 1 ? `${a[0]}` : `${a.slice(0, -1).join(', ')} and ${a[a.length - 1]}`);
  const have = g.disks.map(d => d.n).filter(Boolean).sort((a, b) => a - b);
  return `You have ${have.length === 1 ? 'disk' : 'disks'} ${list(have)} of ${g.of}. ${g.missing.length === 1 ? 'Disk' : 'Disks'} ${list(g.missing)} ${g.missing.length === 1 ? "isn't" : "aren't"} in your library yet.`;
}

export const catalogueAvailable = catalogueOn;
