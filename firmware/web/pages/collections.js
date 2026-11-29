// Collections: groups of disks that go into the drive together (the console's disk sets). The
// list in order (drag, or the arrow buttons, to change it: the first goes in at power-up), and an
// editor per collection: name, title (with catalogue autocomplete), notes, the disks in order,
// its label (made on the Labels page), insert, duplicate, delete. docs/web-api.md §8.
import Page from './page.js';
import { navigate } from '../core/router.js';
import { esc, icon, requester, timeAgo, toast } from '../core/ui.js';
import { fold } from '../core/fold.js';
import { artwork, catalogueOn, describe, diskOf, entry } from '../core/catalogue.js';
import { cleanCollName, uniqueName } from '../core/uploads.js';
import { pickDisks } from './library-shared.js';
import { thumbImg, wireThumbs } from '../core/labelart.js';
import { copiedText } from './library.js';
import '../components/ard-autocomplete.js';

const MAX_DISKS = 10;

export default class CollectionsPage extends Page {
  render(root) {
    root.innerHTML = `
      <div class="lib-layout">
        <div class="lib-main">
          <p class="muted">A collection is a group of disks that go into the drive together, like the disks of one game.
            The drive's button, and the Amiga, change between them. The first in the list goes in at power-up (Settings, Drive: "At power-up").</p>
          <div class="btn-row coll-tools">
            <search class="lib-search"><input type="search" class="q" placeholder="Search collections" aria-label="Search collections"
              data-tip="Type words to find collections by name, title, notes or the names of their disks."></search>
            <ard-button class="new" icon="drawer" tip="Make a new collection: give it a name and choose its disks.">New collection…</ard-button>
          </div>
          <p class="coll-summary muted" aria-live="polite"></p>
          <ol class="coll-list" aria-label="Collections, in order"></ol>
          <div class="coll-empty" hidden></div>
        </div>
        <aside class="detail editor" hidden aria-label="Collection"></aside>
      </div>`;
    this.root = root;
    const $ = s => root.querySelector(s);
    this.$ = $;
    $('.q').addEventListener('input', () => this.drawList());
    $('.new').addEventListener('click', () => this.edit(null));
    const list = $('.coll-list');
    list.addEventListener('click', e => this.listClick(e));
    list.addEventListener('keydown', e => {
      const li = e.target.closest('li[data-id]');
      if (li && e.key === 'Enter' && e.target === li) this.edit(li.dataset.id);
    });
    this.dragList(list, '.coll-item', ids => this.reorder(ids));
    const ed = $('.editor');
    ed.addEventListener('click', e => this.editorClick(e));
    ed.addEventListener('input', e => this.editorInput(e));
    ed.addEventListener('pick', e => this.pickTitle(e.detail.title));
    $('.coll-empty').addEventListener('action', () => this.edit(null));
  }

  onShow(params) {
    this.watch('library.rev', () => this.load(), { now: false });
    this.watch('drive.setId', () => this.load(), { now: false });
    // /collections/new?link=<uid>: from the RFID page's "New collection…"; back there once it's made.
    this.linkUid = params?.[0] === 'new' ? params.query?.get('link') || '' : '';
    this.load().then(() => { if (params?.[0]) this.edit(params[0] === 'new' ? null : params[0]); });
  }

  async load() {
    const seq = (this.seq = (this.seq || 0) + 1);
    try {
      const [c, d] = await Promise.all([this.api.get('/api/collections'), this.api.get('/api/disks', { timeout: 30000 })]);
      if (seq !== this.seq) return;
      this.colls = c.collections;
      this.current = c.current;
      this.disks = d.disks;
      this.diskById = new Map(this.disks.map(x => [x.id, x]));
    } catch (e) {
      if (seq === this.seq) this.$('.coll-summary').textContent = e.message;
      return;
    }
    this.drawList();
    if (this.ed && !this.ed.dirty && this.ed.id) this.edit(this.ed.id, { quiet: true });
  }

  // ---------------------------------------------------------------- the list
  filtered() {
    const words = fold(this.$('.q').value).split(' ').filter(Boolean);
    if (!words.length) return this.colls;
    return this.colls.filter(c => {
      const text = fold([c.name, c.title, c.notes, ...c.disks.map(id => this.diskById.get(id)?.name || '')].join(' '));
      return words.every(w => text.includes(w));
    });
  }

  drawList() {
    if (!this.colls) return;
    const rows = this.filtered();
    const filtering = rows.length !== this.colls.length || this.$('.q').value.trim();
    const list = this.$('.coll-list');
    list.classList.toggle('filtering', !!filtering);
    list.innerHTML = rows.map((c, i) => {
      const inDrive = c.inserted;
      const meta = [`${c.count} ${c.count === 1 ? 'disk' : 'disks'}`, c.lastInserted ? `last in the drive ${timeAgo(c.lastInserted)}` : ''].filter(Boolean).join(' · ');
      return `<li class="coll-item" data-id="${esc(c.id)}" tabindex="0" ${filtering ? '' : 'draggable="true"'} aria-current="${this.ed?.id === c.id}"
          data-tip="${esc(c.blocked ? c.blocked : `Open ${c.name} to change it.`)}">
        <span class="drag" aria-hidden="true">≡</span>
        ${c.label ? `<span class="lbl-thumb ci-thumb">${thumbImg(c.id, c.labelEtag)}</span>` : icon(inDrive ? 'floppy' : 'drawer')}
        <span class="ci-text"><strong>${esc(c.name)}</strong>${c.title && c.title !== c.name ? ` <span class="muted">${esc(c.title)}</span>` : ''}
          <span class="ci-meta muted">${esc(meta)}${inDrive ? ' · <strong>in the drive</strong>' : ''}${c.missing ? ` · ${c.missing} missing` : ''}${c.blocked ? ' · can\'t go in now' : ''}</span></span>
        ${i === 0 && !filtering ? '<span class="badge" data-tip="This collection goes into the drive at power-up when Settings, Drive, At power-up is First collection.">first</span>' : ''}
        <span class="ci-btns">${filtering ? '' : `<button type="button" class="btn up" data-tip="Move this collection up the list." aria-label="Move up" ${i === 0 ? 'disabled' : ''}>▲</button>
          <button type="button" class="btn down" data-tip="Move this collection down the list." aria-label="Move down" ${i === rows.length - 1 ? 'disabled' : ''}>▼</button>`}</span></li>`;
    }).join('');
    wireThumbs(list);
    const n = this.colls.length;
    this.$('.coll-summary').textContent = !n ? '' : filtering ? `${rows.length} of ${n} collections match. Clear the search to change the order.`
      : `${n} ${n === 1 ? 'collection' : 'collections'}. Drag one, or use its arrows, to change the order.`;
    const empty = this.$('.coll-empty');
    empty.hidden = !!rows.length;
    empty.innerHTML = rows.length ? '' : n ? '<ard-empty icon="drawer" text="No collections match."></ard-empty>'
      : `<ard-empty icon="drawer" text="No collections yet." hint="Make one here, or add disks in the Library: disks that belong together are offered as a collection."
          action="New collection…" action-tip="Make a new collection: give it a name and choose its disks."></ard-empty>`;
  }

  listClick(e) {
    const li = e.target.closest('li[data-id]');
    if (!li) return;
    const ids = this.colls.map(c => c.id);
    const i = ids.indexOf(li.dataset.id);
    if (e.target.closest('.up') && i > 0) { [ids[i - 1], ids[i]] = [ids[i], ids[i - 1]]; return this.reorder(ids, li.dataset.id); }
    if (e.target.closest('.down') && i < ids.length - 1) { [ids[i + 1], ids[i]] = [ids[i], ids[i + 1]]; return this.reorder(ids, li.dataset.id); }
    if (!e.target.closest('button')) this.edit(li.dataset.id);
  }

  async reorder(ids, focusId) {
    try {
      const r = await this.api.post('/api/collections/reorder', { ids });
      this.colls = r.collections;
      this.drawList();
      if (focusId) this.$(`.coll-list li[data-id="${CSS.escape(focusId)}"]`)?.focus();
    } catch (e) {
      toast(e.message, { level: 'error' });
      this.load();
    }
  }

  // HTML drag and drop inside a list: onDrop(ids in the new order).
  dragList(list, sel, onDrop) {
    let dragged = null;
    list.addEventListener('dragstart', e => {
      dragged = e.target.closest(sel);
      if (!dragged) return;
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('text/plain', dragged.dataset.id);
      dragged.classList.add('dragging');
    });
    list.addEventListener('dragover', e => {
      if (!dragged) return;
      e.preventDefault();
      const over = e.target.closest(sel);
      if (!over || over === dragged) return;
      const r = over.getBoundingClientRect();
      list.insertBefore(dragged, e.clientY > r.top + r.height / 2 ? over.nextSibling : over);
    });
    list.addEventListener('drop', e => { if (dragged) e.preventDefault(); });
    list.addEventListener('dragend', () => {
      if (!dragged) return;
      dragged.classList.remove('dragging');
      dragged = null;
      onDrop([...list.querySelectorAll(sel)].map(x => x.dataset.id));
    });
  }

  // ---------------------------------------------------------------- the editor
  closeEditor() {
    this.ed = null;
    this.$('.editor').hidden = true;
    this.$('.lib-layout').classList.remove('open');
    this.drawList();
  }

  async edit(id, { quiet = false } = {}) {
    if (this.ed?.dirty && !quiet && id !== this.ed.id && !await requester({
      title: 'Unsaved changes', ok: 'Discard them', okTip: 'Throw the changes away and open the other collection.', danger: true,
      cancelTip: 'Go back to the changes.', text: `${this.ed.c.name || 'The new collection'} has changes that aren't saved. Throw them away?` })) return;
    let c;
    if (id) {
      try {
        c = await this.api.get(`/api/collections/${encodeURIComponent(id)}`);
      } catch (e) {
        if (!quiet) toast(e.message, { level: 'error' });
        return this.closeEditor();
      }
    } else {
      c = { id: '', name: '', title: '', notes: '', disks: [], label: false, catalogueId: null, catalogue: null };
    }
    this.ed = { id: c.id, c, disks: [...c.disks], dirty: false, autoName: !id };
    this.drawEditor();
    this.drawList();
    if (!quiet) this.$('.editor').scrollIntoView({ block: 'nearest' });
  }

  diskName(id) { return this.diskById.get(id)?.name || this.ed.c.diskList?.find(x => x.id === id)?.name || '(no such disk)'; }

  drawEditor() {
    const ed = this.ed, c = ed.c, box = this.$('.editor');
    box.hidden = false;
    this.$('.lib-layout').classList.add('open');
    const isNew = !ed.id;
    box.innerHTML = `
      <div class="detail-head"><h2>${icon('drawer')} <span>${esc(isNew ? 'New collection' : c.name)}</span></h2>
        <button type="button" class="btn d-close" data-tip="Close the collection${isNew ? '' : '. Unsaved changes are kept until you open another one'}." aria-label="Close">×</button></div>
      ${c.inserted ? '<p class="note">This collection is in the drive now.</p>' : ''}
      ${c.blocked ? `<p class="note">${esc(c.blocked)}</p>` : ''}
      <div class="art" hidden><img alt="" loading="lazy"></div>
      <div class="d-fields">
        <label class="inline-field">Name <input type="text" class="e-name" maxlength="64" value="${esc(c.name)}"
          data-tip="The collection's name: shown in lists and used on the drive's console (insert <name>). No commas."></label>
        <p class="e-name-err field-error" hidden></p>
        <div class="inline-field">Title <ard-autocomplete class="e-title" value="${esc(c.title)}" placeholder="${catalogueOn() ? 'Type to look it up in the catalogue' : ''}"
          tip="The software in the collection.${catalogueOn() ? ' Type part of it: titles from the catalogue appear, and choosing one links the collection to it.' : ''}"></ard-autocomplete></div>
        <p class="e-cat muted">${this.catText()}</p>
        <label class="inline-field">Notes <textarea class="e-notes" maxlength="2000" data-tip="Anything worth remembering about this collection.">${esc(c.notes)}</textarea></label>
      </div>
      <section><h3>Disks, in order</h3>
        <ol class="ed-disks" aria-label="The disks, disk 1 first"></ol>
        <p class="e-fill muted" hidden></p>
        <div class="btn-row"><ard-button class="e-add" icon="disk" tip="Choose disks from the library to add to the end of this collection.">Add disks…</ard-button>
          <ard-button class="e-fillbtn" hidden tip="Add the library's disks of this title, in disk order.">Fill from the library</ard-button></div>
      </section>
      ${isNew ? '' : `<section class="coll-label"><h3>Label</h3>
        <div class="cl-row">${c.label ? `<span class="lbl-thumb cl-thumb">${thumbImg(c.id, c.labelEtag, `${c.name}'s label`)}</span>`
          : '<span class="muted">No label yet.</span>'}
          <ard-button class="e-label" icon="label" tip="Make, replace or preview the label for this collection's printed floppy.">${c.label ? 'Edit label…' : 'Make a label…'}</ard-button></div></section>`}
      ${isNew ? (this.linkUid ? `<p class="note">Once it's made, the RFID page links tag ${esc(this.linkUid)} to it.</p>` : '') : `<section class="coll-tags"><h3>Tags</h3>
        <ul class="e-tags"><li class="muted">…</li></ul>
        <div class="btn-row"><ard-button class="e-linktag" icon="tag" tip="Link the tag in a printed floppy to this collection.">Link a tag…</ard-button></div></section>`}
      <div class="btn-row d-actions">
        <ard-button class="e-save" icon="check" tip="Save the changes to this collection.">${isNew ? 'Make collection' : 'Save'}</ard-button>
        ${isNew ? '' : `<ard-button class="e-insert" icon="floppy" tip="Put this collection in the drive, at the disk you choose.">Insert…</ard-button>
          <ard-button class="e-dup" tip="Make a copy of this collection under a new name, with copies of its disks in the same order (a disk belongs to one collection).">Duplicate</ard-button>
          <ard-button class="e-del" icon="trashcan" danger tip="Move this collection to the Trashcan. Its disks stay in the library.">Delete</ard-button>`}
      </div>`;
    wireThumbs(box);
    this.dragList(box.querySelector('.ed-disks'), 'li[data-id]', ids => { ed.disks = ids; this.changed(); this.drawDisks(); });
    this.drawDisks();
    this.validate();
    if (c.catalogueId && catalogueOn()) this.loadArt(c.catalogueId);
    this.drawFill();
    if (!isNew) this.loadTags(ed.id);
  }

  // The RFID tags that put this collection in the drive.
  async loadTags(id) {
    let tags;
    try { tags = (await this.api.get(`/api/tags?coll=${encodeURIComponent(id)}`)).tags; } catch { tags = null; }
    const ul = this.$('.editor .e-tags');
    if (!ul || this.ed?.id !== id) return;
    ul.innerHTML = !tags ? "<li class=\"muted\">The tags couldn't be loaded.</li>" : !tags.length ? '<li class="muted">No tag puts this collection in the drive yet.</li>'
      : tags.map(t => `<li>${icon('tag', 'icon small')} ${esc(t.nickname || t.uid)} <span class="muted">· <code>${esc(t.uid)}</code> · disk ${t.disk}</span></li>`).join('');
  }

  catText() {
    const c = this.ed.c;
    if (!c.catalogueId) return catalogueOn() ? 'Not linked to the catalogue.' : '';
    const t = c.catalogue;
    return `${t ? `From the catalogue: ${esc(describe(t))}` : `Catalogue ID ${esc(c.catalogueId)}`}
      <button type="button" class="btn e-unlink" data-tip="Unlink the collection from the catalogue title. Its title stays.">Unlink</button>`;
  }

  drawDisks() {
    const ed = this.ed, box = this.$('.editor');
    const ol = box.querySelector('.ed-disks');
    ol.innerHTML = ed.disks.map((id, i) => {
      const d = this.diskById.get(id);
      return `<li data-id="${esc(id)}" draggable="true"><span class="drag" aria-hidden="true">≡</span><span class="num">${i + 1}</span>
        <span class="ed-name">${esc(this.diskName(id))}${d?.missing ? ' <span class="badge warn">missing</span>' : ''}${!d ? ' <span class="badge warn">in the Trashcan</span>' : ''}
          ${d?.catalogue?.disk ? ` <span class="muted">${esc(diskOf(d.catalogue.disk, d.catalogue.of))}</span>` : ''}</span>
        <button type="button" class="btn d-up" data-tip="Move this disk up: disk 1 goes in first." aria-label="Move up" ${i === 0 ? 'disabled' : ''}>▲</button>
        <button type="button" class="btn d-down" data-tip="Move this disk down." aria-label="Move down" ${i === ed.disks.length - 1 ? 'disabled' : ''}>▼</button>
        <button type="button" class="btn d-x" data-tip="Take this disk out of the collection. It stays in the library." aria-label="Remove">×</button></li>`;
    }).join('') || '<li class="muted">No disks yet: add some.</li>';
    const add = box.querySelector('.e-add');
    add.disabled = ed.disks.length >= MAX_DISKS;
    add.setAttribute('why', `A collection holds at most ${MAX_DISKS} disks.`);
  }

  async drawFill() {
    const ed = this.ed, box = this.$('.editor');
    const p = box.querySelector('.e-fill'), b = box.querySelector('.e-fillbtn');
    const catId = ed.c.catalogueId;
    p.hidden = b.hidden = true;
    if (!catId) return;
    const mine = this.disks.filter(d => d.catalogue?.id === catId && !ed.disks.includes(d.id))
      .sort((a, c) => (a.catalogue.disk || 99) - (c.catalogue.disk || 99));
    ed.fill = mine;
    let of = 0;
    try { of = (await entry(catId))?.disks?.reduce((m, x) => Math.max(m, x.of || 0), 0) || 0; } catch { of = 0; }
    if (this.ed !== ed) return;
    const have = new Set([...ed.disks.map(id => this.diskById.get(id)?.catalogue).filter(x => x?.id === catId).map(x => x.disk), ...mine.map(d => d.catalogue.disk)]);
    const missing = [];
    for (let n = 1; n <= of; n++) if (!have.has(n)) missing.push(n);
    const parts = [];
    if (mine.length) parts.push(`The library has ${mine.length === 1 ? 'another disk' : `${mine.length} more disks`} of this title: ${mine.map(d => esc(d.name)).join(', ')}.`);
    if (missing.length) parts.push(`${missing.length === 1 ? 'Disk' : 'Disks'} ${missing.join(', ')} of ${of} ${missing.length === 1 ? "isn't" : "aren't"} in your library yet.`);
    p.innerHTML = parts.join(' ');
    p.hidden = !parts.length;
    b.hidden = !mine.length;
  }

  async loadArt(id) {
    let e;
    try { e = await entry(id); } catch { return; }
    const url = artwork(e);
    const art = this.$('.editor .art');
    if (!url || !art || this.ed?.c.catalogueId !== id) return;
    const img = art.querySelector('img');
    img.onload = () => { art.hidden = false; };
    img.onerror = () => { art.hidden = true; };
    img.alt = e.name;
    img.referrerPolicy = 'no-referrer';
    img.src = url;
  }

  changed() {
    this.ed.dirty = true;
    this.validate();
  }

  validate() {
    const ed = this.ed, box = this.$('.editor');
    const name = box.querySelector('.e-name').value.trim();
    let why = '';
    if (!name) why = 'The collection needs a name.';
    else if (name.includes(',')) why = 'A name can\'t contain commas.';
    else if (name.length > 64) why = 'A name can be at most 64 characters.';
    else if (this.colls.some(c => c.id !== ed.id && c.name.toLowerCase() === name.toLowerCase())) why = `There's already a collection called ${name}.`;
    else if (!ed.disks.length) why = 'A collection needs at least one disk.';
    else if (ed.disks.length > MAX_DISKS) why = `A collection holds at most ${MAX_DISKS} disks.`;
    const err = box.querySelector('.e-name-err');
    const nameErr = why && !why.startsWith('A collection');
    err.hidden = !nameErr || (!ed.dirty && !ed.id);
    err.textContent = nameErr ? why : '';
    const save = box.querySelector('.e-save');
    save.disabled = !!why || (!ed.dirty && !!ed.id);
    save.setAttribute('why', why || 'Nothing has changed yet.');
    return !why;
  }

  editorInput(e) {
    if (!this.ed) return;
    if (e.target.closest('.e-name')) this.ed.autoName = false;
    if (e.target.closest('.e-name, .e-title, .e-notes')) this.changed();
  }

  pickTitle(t) {
    const ed = this.ed, box = this.$('.editor');
    ed.c.catalogueId = t.id;
    ed.c.catalogue = t;
    ed.c.title = t.name;
    const name = box.querySelector('.e-name');
    if (ed.autoName || !name.value.trim()) {
      const taken = new Set(this.colls.filter(c => c.id !== ed.id).map(c => c.name.toLowerCase()));
      name.value = uniqueName(t.name, taken);
    }
    box.querySelector('.e-cat').innerHTML = this.catText();
    this.changed();
    this.drawFill();
    this.loadArt(t.id);
  }

  async editorClick(e) {
    const ed = this.ed;
    if (!ed) return;
    const box = this.$('.editor');
    if (e.target.closest('.d-close')) return this.closeEditor();
    if (e.target.closest('.e-unlink')) {
      ed.c.catalogueId = null;
      ed.c.catalogue = null;
      box.querySelector('.e-cat').innerHTML = this.catText();
      box.querySelector('.art').hidden = true;
      this.changed();
      return this.drawFill();
    }
    const li = e.target.closest('.ed-disks li[data-id]');
    if (li) {
      const i = ed.disks.indexOf(li.dataset.id);
      if (e.target.closest('.d-up') && i > 0) [ed.disks[i - 1], ed.disks[i]] = [ed.disks[i], ed.disks[i - 1]];
      else if (e.target.closest('.d-down') && i < ed.disks.length - 1) [ed.disks[i + 1], ed.disks[i]] = [ed.disks[i], ed.disks[i + 1]];
      else if (e.target.closest('.d-x')) ed.disks.splice(i, 1);
      else return;
      this.changed();
      this.drawDisks();
      const sel = e.target.closest('.d-up') ? '.d-up' : e.target.closest('.d-down') ? '.d-down' : null;
      if (sel) box.querySelector(`.ed-disks li[data-id="${CSS.escape(li.dataset.id)}"] ${sel}`)?.focus();
      return;
    }
    const b = e.target.closest('ard-button');
    if (!b) return;
    if (b.classList.contains('e-add')) {
      const picked = await pickDisks(this.disks, { exclude: ed.disks, max: MAX_DISKS - ed.disks.length, title: 'Add disks to the collection' });
      if (!picked.length) return;
      if (ed.disks.length + picked.length > MAX_DISKS) toast(`Only ${MAX_DISKS - ed.disks.length} more fit: a collection holds at most ${MAX_DISKS} disks.`, { level: 'error' });
      ed.disks.push(...picked.slice(0, MAX_DISKS - ed.disks.length).map(d => d.id));
      if (ed.autoName && !box.querySelector('.e-name').value.trim()) {
        const t = picked[0].catalogue?.name || picked[0].title || picked[0].name;
        box.querySelector('.e-name').value = uniqueName(t, new Set(this.colls.map(c => c.name.toLowerCase())));
      }
      this.changed();
      this.drawDisks();
      this.drawFill();
    } else if (b.classList.contains('e-fillbtn')) {
      const room = MAX_DISKS - ed.disks.length;
      ed.disks.push(...(ed.fill || []).slice(0, room).map(d => d.id));
      this.changed();
      this.drawDisks();
      this.drawFill();
    } else if (b.classList.contains('e-save')) {
      await this.save(b);
    } else if (b.classList.contains('e-insert')) {
      await this.insert(b);
    } else if (b.classList.contains('e-dup')) {
      await this.duplicate(b);
    } else if (b.classList.contains('e-del')) {
      await this.remove();
    } else if (b.classList.contains('e-linktag')) {
      navigate(`/rfid/link?coll=${encodeURIComponent(ed.id)}`);
    } else if (b.classList.contains('e-label')) {
      navigate(`/labels/${encodeURIComponent(ed.id)}`);
    }
  }

  body() {
    const ed = this.ed, box = this.$('.editor');
    const body = {
      name: cleanCollName(box.querySelector('.e-name').value), title: box.querySelector('.e-title').value.trim(),
      notes: box.querySelector('.e-notes').value, disks: ed.disks,
      catalogueId: ed.c.catalogueId || null,
    };
    return body;
  }

  async save(b) {
    if (!this.validate()) return;
    const ed = this.ed;
    b.busy = true;
    try {
      const body = this.body();
      // A disk already in another collection is copied for this one (seconds each; ~11 s in the drive's memory).
      const o = { timeout: 300000 };
      const c = ed.id ? await this.api.patch(`/api/collections/${encodeURIComponent(ed.id)}`, body, o) : await this.api.post('/api/collections', body, o);
      toast((ed.id ? `${c.name} is saved.` : `Made the collection ${c.name}.`) + (c.copied ? ` ${copiedText(c.copied)}` : ''));
      this.ed = null;
      if (!ed.id && this.linkUid) {
        const uid = this.linkUid;
        this.linkUid = '';
        return navigate(`/rfid/link/${encodeURIComponent(uid)}?coll=${encodeURIComponent(c.id)}`, { replace: true });
      }
      await this.load();
      this.edit(c.id, { quiet: true });
      if (!ed.id) navigate(`/collections/${encodeURIComponent(c.id)}`, { replace: true });
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async insert(b) {
    const ed = this.ed;
    let disk = 1;
    if (ed.disks.length > 1) {
      const p = requester({
        title: `Insert ${ed.c.name}`, ok: 'Insert', okTip: 'Put the collection in the drive at this disk.',
        html: `<label class="inline-field">Start at <span class="select-wrap"><select class="i-disk" data-tip="Which disk goes in first.">
          ${ed.disks.map((id, i) => `<option value="${i + 1}">Disk ${i + 1}: ${esc(this.diskName(id))}</option>`).join('')}</select></span></label>`,
      });
      const d = document.querySelector('dialog.requester:last-of-type');
      if (!await p) return;
      disk = Number(d.querySelector('.i-disk').value) || 1;
    }
    b.busy = true;
    try {
      toast((await this.api.post(`/api/collections/${encodeURIComponent(ed.id)}/insert`, { disk })).message);
      navigate('/drive');
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async duplicate(b) {
    const ed = this.ed;
    b.busy = true;
    try {
      const body = { ...this.body(), name: uniqueName(`${ed.c.name} copy`, new Set(this.colls.map(c => c.name.toLowerCase()))) };
      const c = await this.api.post('/api/collections', body, { timeout: 300000 });
      toast(`Made ${c.name}, a copy of ${ed.c.name}, with copies of its disks.`);
      this.ed = null;
      await this.load();
      this.edit(c.id);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async remove() {
    const ed = this.ed;
    if (!await requester({ title: 'Delete collection', danger: true, ok: 'Delete', okTip: 'Move the collection to the Trashcan.', cancelTip: 'Keep it.',
      text: `Delete ${ed.c.name}? It goes to the Trashcan and can be put back until the Trashcan is emptied. Its disks stay in the library.${ed.c.inserted ? ' It is in the drive, so the drive will be empty.' : ''}` })) return;
    try {
      toast((await this.api.del(`/api/collections/${encodeURIComponent(ed.id)}`)).message);
      this.ed = null;
      this.closeEditor();
      this.load();
    } catch (e) {
      toast(e.message, { level: 'error' });
    }
  }
}

