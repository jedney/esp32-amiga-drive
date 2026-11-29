// Labels: the label for each collection's printed floppy (one per collection). A gallery of the
// collections with their labels; the label editor (/labels/<id>): a preview with fold and safe
// area guides, how it looks folded and on a floppy, and three ways to get one (make it with
// OpenAI on the drive, copy the prompt into any AI, upload a picture and crop it); making several
// with OpenAI in a row; printing Avery L7164 sheets at true size. docs/web-api.md "Labels".
import Page from './page.js';
import { navigate, href } from '../core/router.js';
import { on } from '../core/ws.js';
import { copyText, esc, icon, requester, toast } from '../core/ui.js';
import { fold } from '../core/fold.js';
import {
  LABEL, SHEET, candidateUrl, downloadText, ensureThumb, guideToggles, labelUrl, loadImage, makeThumb, overlaySvg,
  putPicture, renderCrop,
} from '../core/labelart.js';
import '../components/ard-dropzone.js';
import '../components/ard-slider.js';
import '../components/ard-cycle.js';

const FILTERS = [
  { value: 'all', label: 'All', tip: 'Show every collection.' },
  { value: 'with', label: 'With label', tip: 'Show only collections that have a label.' },
  { value: 'without', label: 'Without label', tip: 'Show only collections that have no label yet.' },
];
const OFFSET_KEY = 'ard.labels.offset';
const GUIDES_KEY = 'ard.labels.guides';
const store = {
  get(k, d) { try { const v = JSON.parse(localStorage.getItem(k)); return v ?? d; } catch { return d; } },
  set(k, v) { try { localStorage.setItem(k, JSON.stringify(v)); } catch { /* private window: not kept */ } },
};
const enc = encodeURIComponent;

export default class LabelsPage extends Page {
  render(root) {
    root.innerHTML = `
      <div class="lbl-gallery-view">
        <p class="muted">Each collection gets one label, for the printed floppy that carries its RFID tag. The label wraps over the floppy's
          bottom edge onto its back. Print them on Avery L7164 sheets (63.5 × 72 mm, 12 to a sheet).</p>
        <div class="btn-row lbl-tools">
          <search class="lib-search"><input type="search" class="q" placeholder="Search collections" aria-label="Search collections"
            data-tip="Type words to find collections by name or title."></search>
          <ard-cycle class="filter" tip="Which collections to show: all of them, those with a label, or those without one."></ard-cycle>
          <ard-button class="sel-all" tip="Select every collection shown, or clear the selection.">Select all</ard-button>
          <ard-button class="bulk" tip="Make labels with OpenAI for the selected collections that have none, one after another.">Make labels with OpenAI…</ard-button>
          <ard-button class="print" icon="label" tip="Print labels on Avery L7164 sheets, at their true size.">Print…</ard-button>
        </div>
        <p class="lbl-summary muted" aria-live="polite"></p>
        <section class="lbl-bulkbox detail" hidden aria-label="Making labels"></section>
        <section class="lbl-printbox detail" hidden aria-label="Print labels"></section>
        <ul class="lbl-grid" aria-label="Collections and their labels"></ul>
        <div class="lbl-empty" hidden></div>
      </div>
      <section class="lbl-editor" hidden aria-label="Label"></section>`;
    const $ = s => root.querySelector(s);
    this.$ = $;
    this.sel = new Set();
    this.guides = store.get(GUIDES_KEY, { folds: true, spine: false, safe: true, corners: false });
    const f = $('.filter');
    f.options = FILTERS;
    f.value = 'all';
    f.addEventListener('change', () => this.drawGrid());
    $('.q').addEventListener('input', () => this.drawGrid());
    $('.sel-all').addEventListener('click', () => this.selectAll());
    $('.bulk').addEventListener('click', () => this.bulk());
    $('.print').addEventListener('click', () => this.openPrint());
    const grid = $('.lbl-grid');
    grid.addEventListener('click', e => this.gridClick(e));
    grid.addEventListener('change', e => {
      const cb = e.target.closest('input.pick');
      if (!cb) return;
      if (cb.checked) this.sel.add(cb.dataset.id); else this.sel.delete(cb.dataset.id);
      this.drawTools();
      this.drawPrint();
    });
    $('.lbl-printbox').addEventListener('click', e => this.printClick(e));
    $('.lbl-printbox').addEventListener('input', e => this.printInput(e));
    $('.lbl-printbox').addEventListener('change', e => this.printInput(e));
    $('.lbl-bulkbox').addEventListener('click', e => { if (e.target.closest('.bk-stop')) this.stopBulk(); });
    const ed = $('.lbl-editor');
    ed.addEventListener('click', e => this.edClick(e));
    ed.addEventListener('input', e => this.edInput(e));
    ed.addEventListener('change', e => this.edInput(e));
    ed.addEventListener('files', e => this.pickFile(e.detail.files));
  }

  onShow(params) {
    this._offs.push(on('job', m => this.onJob(m)));
    this.watch('library.rev', () => this.load(), { now: false });
    this.load().then(() => {
      if (params?.[0]) this.openEditor(params[0]);
      else this.closeEditor(false);
    });
  }

  onHide() { this.closeEditor(false); }

  async load() {
    const seq = (this.seq = (this.seq || 0) + 1);
    try {
      const [c, s] = await Promise.all([this.api.get('/api/collections'), this.api.get('/api/labels/status')]);
      if (seq !== this.seq) return;
      this.colls = c.collections;
      this.status = s;
    } catch (e) {
      if (seq === this.seq) this.$('.lbl-summary').textContent = e.message;
      return;
    }
    for (const id of [...this.sel]) if (!this.colls.some(c => c.id === id)) this.sel.delete(id);
    this.drawGrid();
    this.drawPrint();
    if (this.ed && !this.ed.busy) this.refreshEditor();
  }

  // ---------------------------------------------------------------- the gallery
  shown() {
    if (!this.colls) return [];
    const words = fold(this.$('.q').value).split(' ').filter(Boolean);
    const f = this.$('.filter').value;
    return this.colls.filter(c => (f === 'all' || (f === 'with') === !!c.label) &&
      (!words.length || words.every(w => fold(`${c.name} ${c.title}`).includes(w))));
  }

  drawGrid() {
    if (!this.colls) return;
    const rows = this.shown();
    this.$('.lbl-grid').innerHTML = rows.map(c => `
      <li class="lbl-card" data-id="${esc(c.id)}">
        <label class="lbl-pick"><input type="checkbox" class="pick" data-id="${esc(c.id)}" ${this.sel.has(c.id) ? 'checked' : ''}
          data-tip="Select ${esc(c.name)} for printing or for making labels with OpenAI."><span class="visually-hidden">Select</span></label>
        <button type="button" class="lbl-open" data-tip="${esc(c.label ? `Open ${c.name}'s label: preview, replace or delete it.` : `Make a label for ${c.name}.`)}">
          <span class="lbl-thumb">${c.label ? `<img alt="" loading="lazy" decoding="async" src="${esc(labelUrl(c.id, c.labelEtag, { thumb: true }))}">`
            : `<span class="lbl-none">${icon('label')}<span>No label yet — make one</span></span>`}</span>
          <span class="lbl-name">${esc(c.name)}</span>
        </button>
      </li>`).join('');
    for (const img of this.$('.lbl-grid').querySelectorAll('img')) {
      img.addEventListener('error', () => this.thumbMissing(img), { once: true });
    }
    const n = this.colls.length, have = this.colls.filter(c => c.label).length;
    this.$('.lbl-summary').textContent = !n ? '' : `${n} ${n === 1 ? 'collection' : 'collections'}, ${have} with a label.` +
      (rows.length !== n ? ` ${rows.length} shown.` : '') + (this.sel.size ? ` ${this.sel.size} selected.` : '');
    const empty = this.$('.lbl-empty');
    empty.hidden = !!rows.length;
    empty.innerHTML = rows.length ? '' : n ? '<ard-empty icon="label" text="No collections match."></ard-empty>'
      : '<ard-empty icon="label" text="No collections yet." hint="Labels belong to collections: make one on the Collections page first."></ard-empty>';
    this.drawTools();
  }

  // A label with no thumbnail yet (copied in on a PC, or just made): draw one from the label.
  async thumbMissing(img) {
    const id = img.closest('.lbl-card')?.dataset.id;
    const c = this.colls?.find(x => x.id === id);
    if (!c?.label) return;
    if (await ensureThumb(id, c.labelEtag)) img.src = labelUrl(id, `${c.labelEtag}-${Date.now()}`, { thumb: true });
    else img.replaceWith(Object.assign(document.createElement('span'), { className: 'lbl-none', textContent: "The label's picture couldn't be shown." }));
  }

  drawTools() {
    const withoutSel = [...this.sel].filter(id => !this.colls?.find(c => c.id === id)?.label);
    const b = this.$('.bulk');
    const s = this.status || {};
    const why = !s.keySet ? 'Add your OpenAI API key in Settings → Labels first.' : !s.internetOk ? s.why
      : this.bulkRun ? 'Labels are being made already.' : !withoutSel.length ? 'Select collections without a label first.' : '';
    b.disabled = !!why;
    b.setAttribute('why', why);
    this.$('.sel-all').textContent = this.sel.size ? 'Clear selection' : 'Select all';
  }

  selectAll() {
    if (this.sel.size) this.sel.clear();
    else for (const c of this.shown()) this.sel.add(c.id);
    this.drawGrid();
    this.drawPrint();
  }

  gridClick(e) {
    const b = e.target.closest('.lbl-open');
    if (b) navigate(`/labels/${enc(b.closest('.lbl-card').dataset.id)}`);
  }

  // ---------------------------------------------------------------- making labels with OpenAI
  // Waits for a label job to end: the WebSocket's job messages, or the status every 2 s.
  waitJob(jobId, onProgress) {
    return new Promise(resolve => {
      let done = false;
      const end = m => { if (done) return; done = true; off(); clearInterval(t); resolve(m); };
      const off = on('job', m => {
        if (m.kind !== 'label' || m.id !== jobId) return;
        if (m.state === 'running') onProgress?.(m); else end(m);
      });
      const t = setInterval(async () => {
        try {
          const s = await this.api.get('/api/labels/status');
          const j = s.job;
          if (j && j.id === jobId) {
            if (j.state === 'running') onProgress?.(j);
            else end({ ...j, candidate: j.state === 'done' ? candidateUrl(j.coll, jobId) : '' });
          }
        } catch { /* try again */ }
      }, 2000);
    });
  }

  async bulk() {
    const ids = [...this.sel].filter(id => !this.colls.find(c => c.id === id)?.label);
    if (!ids.length) return;
    if (!await requester({ title: 'Make labels with OpenAI', ok: 'Make them', okTip: 'Start making the labels, one after another.',
      text: `This makes ${ids.length} ${ids.length === 1 ? 'picture' : 'pictures'}, each charged to your OpenAI account. Each takes up to 2 minutes; the labels are kept as they come.` })) return;
    const run = this.bulkRun = { stop: false, done: 0, failed: 0, total: ids.length };
    const box = this.$('.lbl-bulkbox');
    box.hidden = false;
    this.drawTools();
    const draw = (name, msg) => {
      box.innerHTML = `<h3>${icon('label')} Making labels: ${Math.min(run.total, run.done + run.failed + 1)} of ${run.total}</h3>
        <ard-progress class="bk-prog" label="Labels made"></ard-progress>
        <p>${esc(name)}: ${esc(msg)}</p>
        <div class="btn-row"><ard-button class="bk-stop" danger tip="Stop after the label being made now is cancelled. Labels already made stay.">Stop</ard-button></div>`;
      box.querySelector('.bk-prog').update?.(run.done + run.failed, run.total);
    };
    for (const id of ids) {
      if (run.stop) break;
      const c = this.colls.find(x => x.id === id);
      if (!c) continue;
      draw(c.name, 'Contacting OpenAI…');
      let r;
      try {
        r = await this.api.post(`/api/labels/${enc(id)}/generate`, {}, { timeout: 30000 });
      } catch (e) {
        toast(`${c.name}: ${e.message}`, { level: 'error' });
        run.failed++;
        if (e.code === 'no_key' || e.code === 'no_internet') break;
        continue;
      }
      run.job = r.jobId;
      const m = await this.waitJob(r.jobId, p => draw(c.name, p.msg));
      if (m.state === 'done') {
        try {
          const a = await this.api.post(`/api/labels/${enc(id)}/accept`, {});
          await ensureThumb(id, a.etag);
          run.done++;
          if (m.notice) toast(`${c.name}: ${m.notice}`);
        } catch (e) {
          toast(`${c.name}: ${e.message}`, { level: 'error' });
          run.failed++;
        }
      } else {
        if (m.state === 'failed') toast(`${c.name}: ${m.msg}`, { level: 'error' });
        run.failed++;
      }
    }
    toast(`Made ${run.done} ${run.done === 1 ? 'label' : 'labels'}${run.failed ? `; ${run.failed} not made` : ''}.`);
    this.bulkRun = null;
    box.hidden = true;
    box.innerHTML = '';
    this.load();
  }

  stopBulk() {
    if (!this.bulkRun) return;
    this.bulkRun.stop = true;
    this.api.post('/api/labels/cancel', {}).catch(() => {});
  }

  onJob(m) {
    if (m.kind !== 'label' || !this.ed || m.coll !== this.ed.id || this.bulkRun) return;
    this.ed.job = m;
    this.drawJob();
    if (m.state !== 'running') {
      if (m.state === 'done') {
        this.ed.candidate = m.candidate || candidateUrl(m.coll, m.id);
        if (m.notice) toast(m.notice);
        this.drawPreview();
      } else if (m.state === 'failed') {
        toast(m.msg, { level: 'error' });
      }
      this.ed.job = null;
      this.drawJob();
    }
  }

  // ---------------------------------------------------------------- the editor
  closeEditor(go = true) {
    this.dropCrop();
    this.ed = null;
    this.$('.lbl-editor').hidden = true;
    this.$('.lbl-editor').innerHTML = '';
    this.$('.lbl-gallery-view').hidden = false;
    this.setTitle('Labels');
    if (go) navigate('/labels');
  }

  async openEditor(id) {
    const c = this.colls?.find(x => x.id === id);
    if (!c) {
      toast(`There's no collection ${id}.`, { level: 'error' });
      return this.closeEditor();
    }
    this.$('.lbl-gallery-view').hidden = true;
    this.ed = { id, c, tab: 'openai', view: 'picture', skip: new Set(), crop: null, candidate: '', job: null, rx: -20, ry: 0 };
    this.setTitle(`Label: ${c.name}`);
    this.drawEditor();
    try {
      const [p, s] = await Promise.all([this.api.get(`/api/labels/${enc(id)}/prompt`), this.api.get('/api/labels/status')]);
      if (this.ed?.id !== id) return;
      this.ed.prompt = p;
      this.status = s;
      if (s.job && s.job.coll === id) {
        if (s.job.state === 'running') this.ed.job = s.job;
      }
    } catch (e) {
      toast(e.message, { level: 'error' });
    }
    if (this.ed?.id !== id) return;
    // A candidate made earlier (and not yet accepted or thrown away) is still on the drive.
    if (this.ed.prompt?.candidate) this.ed.candidate = candidateUrl(id);
    this.drawWays();
    this.drawPreview();
    this.drawJob();
  }

  refreshEditor() {
    const c = this.colls.find(x => x.id === this.ed.id);
    if (!c) return this.closeEditor();
    const changed = c.labelEtag !== this.ed.c.labelEtag;
    this.ed.c = c;
    this.$('.lbl-editor .ed-name').textContent = c.name;
    if (changed) this.drawPreview();
  }

  drawEditor() {
    const ed = this.ed, box = this.$('.lbl-editor');
    box.hidden = false;
    box.innerHTML = `
      <div class="detail-head"><h2>${icon('label')} <span class="ed-name">${esc(ed.c.name)}</span></h2>
        <ard-button class="ed-back" tip="Back to all the collections' labels.">All labels</ard-button></div>
      <div class="lbl-ed">
        <div class="lbl-left">
          <div class="tabs lbl-viewtabs" role="tablist" aria-label="How to show the label">
            ${[['picture', 'Picture', 'The label as printed, with guides for the folds and safe areas.'],
               ['folded', 'As it will look', 'The three parts once folded: the front upright, the spine and back flap turned the right way up.'],
               ['floppy', 'On a floppy', 'The label stuck on a floppy disk. Turn and tilt it with the sliders.']]
              .map(([v, l, t]) => `<button type="button" role="tab" class="vt" data-view="${v}" aria-selected="${ed.view === v}" data-tip="${esc(t)}">${esc(l)}</button>`).join('')}
          </div>
          <div class="lbl-preview"></div>
          ${guideToggles(this.guides)}
          <div class="lbl-cand" hidden></div>
          <div class="btn-row lbl-cur-btns"></div>
        </div>
        <div class="lbl-right">
          <div class="tabs lbl-waytabs" role="tablist" aria-label="Ways to get a label">
            ${[['openai', 'Make with OpenAI', 'Have the drive ask OpenAI to draw the label.'],
               ['prompt', 'Copy the prompt', 'Copy the ready-made description into the AI of your choice.'],
               ['upload', 'Upload a picture', 'Use any picture: crop it to the label.']]
              .map(([v, l, t]) => `<button type="button" role="tab" class="wt" data-way="${v}" aria-selected="${ed.tab === v}" data-tip="${esc(t)}">${esc(l)}</button>`).join('')}
          </div>
          <div class="lbl-way"><p class="muted">…</p></div>
          <p class="muted lbl-sdtip">You can also copy a picture onto the SD card on a computer, into amiga/labels/${esc(this.folderHint())}/:
            the drive uses it when the card goes back in.</p>
        </div>
      </div>`;
    this.drawPreview();
  }

  folderHint() { return (this.ed.c.name || '').replace(/[/\\:*?"<>|,]/g, '').trim() || this.ed.id; }

  // ---- the preview
  hasLabel() { return !!this.ed.c.label; }
  curUrl() { return labelUrl(this.ed.id, this.ed.c.labelEtag); }

  drawPreview() {
    const ed = this.ed;
    if (!ed) return;
    const box = this.$('.lbl-editor .lbl-preview');
    const url = this.hasLabel() ? this.curUrl() : '';
    const pic = src => src ? `<img alt="" src="${esc(src)}">` : `<span class="lbl-none">${icon('label')}<span>No label yet</span></span>`;
    const L = LABEL;
    if (ed.view === 'picture') {
      box.innerHTML = `<div class="lbl-frame">${pic(url)}${overlaySvg(this.guides)}</div>`;
    } else if (ed.view === 'folded') {
      box.innerHTML = !url ? `<div class="lbl-frame">${pic('')}</div>` : `<div class="lbl-folded" style="--src:url('${esc(url)}')">
        <figure><div class="strip front" style="--h:${L.fold1}"></div><figcaption>Front of the disk</figcaption></figure>
        <figure><div class="strip spine flip" style="--h:${L.fold2 - L.fold1};--y:${L.fold1}"></div><figcaption>Spine (bottom edge), seen from above</figcaption></figure>
        <figure><div class="strip back flip" style="--h:${L.h - L.fold2};--y:${L.fold2}"></div><figcaption>Back flap, with the disk turned over</figcaption></figure></div>`;
    } else {
      box.innerHTML = this.floppyMarkup(url);
    }
    this.drawCurrentButtons();
    this.drawCandidate();
  }

  // A 3.5" floppy (90 × 94 × 3.3 mm) as three faces in CSS 3D, the label's parts on them.
  floppyMarkup(url) {
    const ed = this.ed, L = LABEL;
    const part = (cls, y, h) => url ? `<div class="fl-label ${cls}" style="--src:url('${esc(url)}');--y:${y};--h:${h}"></div>` : '';
    return `<div class="fl-scene" style="--rx:${ed.rx}deg;--ry:${ed.ry}deg">
        <div class="fl-box">
          <div class="fl-face fl-front"><span class="fl-shutter"></span>${part('lf', 0, L.fold1)}</div>
          <div class="fl-face fl-back"><span class="fl-shutter"></span><span class="fl-hub"></span>${part('lb flip', L.fold2, L.h - L.fold2)}</div>
          <div class="fl-face fl-bottom">${part('ls flip', L.fold1, L.fold2 - L.fold1)}</div>
          <div class="fl-face fl-top"></div>
        </div>
      </div>
      <div class="fl-ctl">
        <label class="inline-field">Turn <ard-slider class="fl-ry" min="-180" max="180" step="5" value="${ed.ry}" unit="°" label="Turn"
          tip="Turn the floppy round to see its back."></ard-slider></label>
        <label class="inline-field">Tilt <ard-slider class="fl-rx" min="-90" max="90" step="5" value="${ed.rx}" unit="°" label="Tilt"
          tip="Tilt the floppy to see its bottom edge, where the spine goes."></ard-slider></label>
      </div>`;
  }

  drawCurrentButtons() {
    const row = this.$('.lbl-editor .lbl-cur-btns');
    if (!row) return;
    row.innerHTML = this.hasLabel() ? `
      <a class="btn" href="${esc(this.curUrl())}" download="${esc(this.ed.c.name)}-label.jpg" data-tip="Save the label's picture on this computer.">Download</a>
      <ard-button class="cur-del" icon="trashcan" danger tip="Delete this collection's label. You can make or upload another.">Delete label</ard-button>` : '';
  }

  drawCandidate() {
    const ed = this.ed, box = this.$('.lbl-editor .lbl-cand');
    if (!box) return;
    box.hidden = !ed.candidate;
    if (!ed.candidate) { box.innerHTML = ''; return; }
    box.innerHTML = `<h3>The new label</h3>
      <div class="lbl-frame small"><img alt="The new label" src="${esc(ed.candidate)}">${overlaySvg(this.guides)}</div>
      <div class="btn-row">
        <ard-button class="c-use" icon="check" tip="Keep the new label${this.hasLabel() ? ' in place of the current one' : ''}.">Use this one</ard-button>
        <ard-button class="c-again" tip="Ask OpenAI for another picture. It is charged to your OpenAI account again.">Try again</ard-button>
        <ard-button class="c-discard" danger tip="Throw the new label away. The current one stays.">Discard</ard-button>
      </div>`;
  }

  // ---- the three ways
  drawWays() {
    const ed = this.ed;
    if (!ed) return;
    for (const t of this.$('.lbl-editor').querySelectorAll('.wt')) t.setAttribute('aria-selected', String(t.dataset.way === ed.tab));
    const box = this.$('.lbl-editor .lbl-way');
    const p = ed.prompt;
    if (!p) { box.innerHTML = '<p class="muted">The label\'s details couldn\'t be loaded.</p>'; return; }
    if (ed.tab === 'openai') box.innerHTML = this.openaiMarkup(p);
    else if (ed.tab === 'prompt') box.innerHTML = this.promptMarkup(p);
    else box.innerHTML = this.uploadMarkup();
    if (ed.tab === 'prompt') this.rebuildPrompt();
    if (ed.tab === 'upload' && ed.crop) this.drawCrop();
    this.drawJob();
  }

  refsMarkup(p, ticks) {
    if (!p.references?.length) return '';
    return `<div class="lbl-refs">${p.references.map(r => `
      <figure class="lbl-ref">
        <a href="${esc(r.url)}" target="_blank" rel="noreferrer noopener" data-tip="Open the ${esc(r.kind.toLowerCase())} picture from the catalogue in a new tab.">
          <img alt="${esc(r.kind)}" src="${esc(r.url)}" referrerpolicy="no-referrer" loading="lazy"></a>
        <figcaption>${ticks ? `<label><input type="checkbox" class="ref-tick" data-url="${esc(r.url)}" ${this.ed.skip.has(r.url) ? '' : 'checked'}
          data-tip="Send this picture to OpenAI with the request. Untick it to leave it out."> ${esc(r.kind)}</label>` : esc(r.kind)}${r.region ? ` <span class="muted">${esc(r.region)}</span>` : ''}</figcaption>
      </figure>`).join('')}</div>`;
  }

  openaiMarkup(p) {
    const s = this.status || {};
    const note = !s.keySet ? `<p class="note">Add your OpenAI API key in <a href="${esc(href('/settings/labels'))}" data-tip="Open the label settings.">Settings → Labels</a> first.
        Each picture is charged to your OpenAI account.</p>`
      : !s.internetOk ? `<p class="note">${esc(s.why)}</p>` : '';
    const refs = p.refsOn ? this.refsMarkup(p, true)
      : p.references?.length ? '<p class="muted">Sending the original artwork is off (Settings → Labels).</p>' : '';
    return `${note}
      ${refs ? `<h3>Original artwork sent as examples</h3>${refs}` : ''}
      <label class="lbl-content">What the label shows <span class="muted">(you can change it)</span>
        <textarea class="g-content" rows="12" spellcheck="true" data-tip="The label's details as the drive sends them. Change anything you like before making it.">${esc(this.ed.gContent ?? p.generateSection)}</textarea></label>
      <div class="btn-row">
        <ard-button class="g-make" icon="label" tip="Sends these details to OpenAI to draw the label. Takes up to 2 minutes and is charged to your OpenAI account.">Make label</ard-button>
        <ard-button class="g-reset" tip="Put back the details the drive made from the collection and the catalogue.">Reset the details</ard-button>
      </div>
      <div class="lbl-job" aria-live="polite"></div>`;
  }

  promptMarkup(p) {
    return `<p class="muted">Paste this into the AI of your choice, then upload the picture it makes in the next tab.</p>
      <label class="lbl-content">What the label shows <span class="muted">(change it here; the prompt below follows)</span>
        <textarea class="c-content" rows="10" spellcheck="true" data-tip="The label's details. Change them here: the whole prompt below is rebuilt as you type.">${esc(this.ed.cContent ?? p.contentSection)}</textarea></label>
      <label class="lbl-content">The whole prompt
        <textarea class="c-prompt" rows="12" readonly data-tip="The prompt to copy: the label brief with this collection's details in it."></textarea></label>
      <div class="btn-row">
        <ard-button class="c-copy" tip="Copy the whole prompt, to paste into another AI.">Copy</ard-button>
        <ard-button class="c-dl" tip="Save the whole prompt as a text file.">Download as .txt</ard-button>
      </div>
      ${p.references?.length ? `<h3>Reference artwork from the catalogue</h3>
        <p class="muted" data-tip="Their addresses are in the prompt already.">If your AI can't open links, download these and attach them with the prompt, so it copies the original look.</p>
        ${this.refsMarkup(p, false)}` : ''}`;
  }

  uploadMarkup() {
    return `<ard-dropzone class="u-drop" single accept="image/*" icon="label" label="Drop a picture here, or click to choose one"
        tip="Choose any picture for the label: you crop it to the label's shape next."></ard-dropzone>
      <div class="lbl-crop" hidden>
        <div class="crop-frame" tabindex="0" data-tip="Drag the picture to move it; use the mouse wheel, pinch or the slider to zoom.">
          <img alt="" draggable="false">${overlaySvg(this.guides)}</div>
        <label class="inline-field">Zoom <ard-slider class="u-zoom" min="10" max="400" step="1" value="100" unit="%" label="Zoom"
          tip="Make the picture bigger or smaller inside the label."></ard-slider></label>
        <div class="btn-row">
          <ard-button class="u-fit" tip="Show the whole picture inside the label (white paper may show at the sides).">Fit</ard-button>
          <ard-button class="u-fill" tip="Fill the whole label with the picture (its edges may be cut off).">Fill</ard-button>
          <ard-button class="u-use" icon="check" tip="Save the label as shown in the frame, at 1500 × 1700 pixels (600 dpi).">Use this</ard-button>
        </div>
      </div>`;
  }

  rebuildPrompt() {
    const ed = this.ed, p = ed.prompt, box = this.$('.lbl-editor');
    const c = (box.querySelector('.c-content')?.value ?? p.contentSection).replace(/\n+$/, '');
    let full = p.before + c + p.after;
    if (!full.endsWith('\n')) full += '\n';
    ed.fullPrompt = full;
    const out = box.querySelector('.c-prompt');
    if (out) out.value = full;
  }

  drawJob() {
    const ed = this.ed, box = this.$('.lbl-editor .lbl-job');
    const make = this.$('.lbl-editor .g-make');
    const s = this.status || {};
    if (make) {
      const why = !s.keySet ? 'Add your OpenAI API key in Settings → Labels first.' : !s.internetOk ? s.why
        : ed.job ? 'A label is being made.' : s.busy && !ed.job ? 'A label is being made for another collection.' : '';
      make.disabled = !!why;
      make.setAttribute('why', why);
    }
    if (!box) return;
    box.innerHTML = ed.job ? `<p class="lbl-progress">${icon('label')} ${esc(ed.job.msg || 'Making the label…')}</p>
      <ard-button class="g-stop" danger tip="Stop making this label. Nothing is changed, but OpenAI may still charge for it.">Stop</ard-button>` : '';
  }

  // ---- clicks and typing in the editor
  async edClick(e) {
    const ed = this.ed;
    if (!ed) return;
    const vt = e.target.closest('.vt');
    if (vt) {
      ed.view = vt.dataset.view;
      for (const t of this.$('.lbl-editor').querySelectorAll('.vt')) t.setAttribute('aria-selected', String(t === vt));
      return this.drawPreview();
    }
    const wt = e.target.closest('.wt');
    if (wt) { ed.tab = wt.dataset.way; return this.drawWays(); }
    const b = e.target.closest('ard-button');
    if (!b) return;
    const cls = b.classList;
    if (cls.contains('ed-back')) return this.closeEditor();
    if (cls.contains('g-make') || cls.contains('c-again')) return this.make(b);
    if (cls.contains('g-reset')) { ed.gContent = undefined; return this.drawWays(); }
    if (cls.contains('g-stop')) return this.api.post('/api/labels/cancel', {}).catch(err => toast(err.message, { level: 'error' }));
    if (cls.contains('c-use')) return this.accept(b);
    if (cls.contains('c-discard')) return this.discard(b);
    if (cls.contains('cur-del')) return this.removeLabel(b);
    if (cls.contains('c-copy')) { this.rebuildPrompt(); return copyText(ed.fullPrompt); }
    if (cls.contains('c-dl')) { this.rebuildPrompt(); return downloadText(`${this.folderHint()}-label-prompt.txt`, ed.fullPrompt); }
    if (cls.contains('u-fit')) return this.cropFit(false);
    if (cls.contains('u-fill')) return this.cropFit(true);
    if (cls.contains('u-use')) return this.useCrop(b);
  }

  edInput(e) {
    const ed = this.ed;
    if (!ed) return;
    const t = e.target;
    if (t.matches?.('[data-guide]')) {
      this.guides = { ...this.guides, [t.dataset.guide]: t.checked };
      store.set(GUIDES_KEY, this.guides);
      for (const s of this.$('.lbl-editor').querySelectorAll('.lbl-guides')) s.outerHTML = overlaySvg(this.guides);
      return;
    }
    if (t.matches?.('.g-content')) { ed.gContent = t.value; return; }
    if (t.matches?.('.c-content')) { ed.cContent = t.value; return this.rebuildPrompt(); }
    if (t.matches?.('.ref-tick')) { if (t.checked) ed.skip.delete(t.dataset.url); else ed.skip.add(t.dataset.url); return; }
    const sl = t.closest?.('ard-slider');
    if (sl?.classList.contains('fl-rx') || sl?.classList.contains('fl-ry')) {
      ed[sl.classList.contains('fl-rx') ? 'rx' : 'ry'] = sl.value;
      const sc = this.$('.lbl-editor .fl-scene');
      sc?.style.setProperty('--rx', `${ed.rx}deg`);
      sc?.style.setProperty('--ry', `${ed.ry}deg`);
      return;
    }
    if (sl?.classList.contains('u-zoom') && ed.crop) {
      const c = ed.crop, frame = this.cropFrame();
      const cx = frame.w / 2, cy = frame.h / 2;
      const ns = c.fill * sl.value / 100;
      c.x = cx - (cx - c.x) * ns / c.scale;
      c.y = cy - (cy - c.y) * ns / c.scale;
      c.scale = ns;
      this.placeCrop();
    }
  }

  async make(b) {
    const ed = this.ed;
    const content = ed.gContent ?? ed.prompt?.generateSection ?? '';
    b.busy = true;
    try {
      const r = await this.api.post(`/api/labels/${enc(ed.id)}/generate`, { content, skipRefs: [...ed.skip] }, { timeout: 30000 });
      ed.job = { id: r.jobId, state: 'running', msg: 'Contacting OpenAI…', coll: ed.id };
      this.drawJob();
      // Without the WebSocket (polling), the job's end comes from its status.
      const m = await this.waitJob(r.jobId, p => { if (this.ed === ed) { ed.job = { ...ed.job, ...p }; this.drawJob(); } });
      if (this.ed === ed && ed.job) this.onJob({ ...m, kind: 'label', coll: ed.id });
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async accept(b) {
    const ed = this.ed;
    b.busy = true;
    try {
      const r = await this.api.post(`/api/labels/${enc(ed.id)}/accept`, {});
      ed.candidate = '';
      await ensureThumb(ed.id, r.etag);
      toast(r.message);
      await this.load();
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async discard(b) {
    const ed = this.ed;
    b.busy = true;
    try {
      toast((await this.api.post(`/api/labels/${enc(ed.id)}/discard`, {})).message);
      ed.candidate = '';
      this.drawCandidate();
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  async removeLabel(b) {
    const ed = this.ed;
    if (!await requester({ title: 'Delete label', danger: true, ok: 'Delete', okTip: 'Delete the label picture for good.', cancelTip: 'Keep it.',
      text: `Delete ${ed.c.name}'s label? The picture is deleted for good (download it first to keep a copy).` })) return;
    b.busy = true;
    try {
      toast((await this.api.del(`/api/labels/${enc(ed.id)}`)).message);
      await this.load();
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  // ---- the crop tool
  async pickFile(files) {
    const f = files?.[0]?.file;
    if (!f || !this.ed) return;
    if (!/^image\//.test(f.type) && !/\.(jpe?g|png|webp|gif|bmp|avif)$/i.test(f.name)) return toast(`${f.name} isn't a picture.`, { level: 'error' });
    let img;
    try { img = await loadImage(f); } catch (e) { return toast(e.message, { level: 'error' }); }
    this.dropCrop();
    // The frame shows the file through a URL of its own (loadImage's is revoked once decoded).
    this.ed.crop = { img, url: URL.createObjectURL(f), name: f.name, scale: 1, x: 0, y: 0, fill: 1 };
    this.drawCrop();
  }

  dropCrop() {
    if (this.ed?.crop?.url) URL.revokeObjectURL(this.ed.crop.url);
    if (this.ed) this.ed.crop = null;
  }

  cropFrame() {
    const el = this.$('.lbl-editor .crop-frame');
    const r = el.getBoundingClientRect();
    return { el, w: r.width, h: r.height };
  }

  drawCrop() {
    const box = this.$('.lbl-editor .lbl-crop');
    if (!box) return;
    box.hidden = false;
    const c = this.ed.crop;
    const img = box.querySelector('.crop-frame img');
    img.src = c.url;
    if (!this.cropWired) this.wireCrop();
    requestAnimationFrame(() => this.cropFit(true));
  }

  cropFit(fill) {
    const c = this.ed?.crop;
    if (!c) return;
    const f = this.cropFrame();
    const iw = c.img.naturalWidth, ih = c.img.naturalHeight;
    c.fill = Math.max(f.w / iw, f.h / ih);
    c.scale = fill ? c.fill : Math.min(f.w / iw, f.h / ih);
    c.x = (f.w - iw * c.scale) / 2;
    c.y = (f.h - ih * c.scale) / 2;
    this.placeCrop();
  }

  placeCrop() {
    const c = this.ed.crop, box = this.$('.lbl-editor .lbl-crop');
    const img = box.querySelector('.crop-frame img');
    img.style.width = `${c.img.naturalWidth * c.scale}px`;
    img.style.height = `${c.img.naturalHeight * c.scale}px`;
    img.style.translate = `${c.x}px ${c.y}px`;
    const z = box.querySelector('.u-zoom');
    if (z) z.value = Math.round(c.scale / c.fill * 100);
  }

  // Drag to move, the wheel or a pinch to zoom (pointer events; the editor's markup is redrawn
  // per tab, so the listeners go on the editor and look for the frame).
  wireCrop() {
    this.cropWired = true;
    const ed0 = this.$('.lbl-editor');
    const pts = new Map();
    let last = null;
    const zoomAt = (k, px, py) => {
      const c = this.ed?.crop;
      if (!c) return;
      const ns = Math.min(c.fill * 4, Math.max(c.fill * 0.1, c.scale * k));
      c.x = px - (px - c.x) * ns / c.scale;
      c.y = py - (py - c.y) * ns / c.scale;
      c.scale = ns;
      this.placeCrop();
    };
    const local = e => { const r = this.cropFrame().el.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top]; };
    ed0.addEventListener('pointerdown', e => {
      const fr = e.target.closest('.crop-frame');
      if (!fr || !this.ed?.crop) return;
      fr.setPointerCapture(e.pointerId);
      pts.set(e.pointerId, local(e));
      last = null;
    });
    ed0.addEventListener('pointermove', e => {
      if (!pts.has(e.pointerId) || !this.ed?.crop) return;
      const c = this.ed.crop, prev = pts.get(e.pointerId), cur = local(e);
      pts.set(e.pointerId, cur);
      if (pts.size === 1) {
        c.x += cur[0] - prev[0];
        c.y += cur[1] - prev[1];
        this.placeCrop();
      } else if (pts.size === 2) {
        const [a, b] = [...pts.values()];
        const d = Math.hypot(a[0] - b[0], a[1] - b[1]);
        if (last) zoomAt(d / last, (a[0] + b[0]) / 2, (a[1] + b[1]) / 2);
        last = d;
      }
    });
    const up = e => { pts.delete(e.pointerId); last = null; };
    ed0.addEventListener('pointerup', up);
    ed0.addEventListener('pointercancel', up);
    ed0.addEventListener('wheel', e => {
      if (!e.target.closest('.crop-frame') || !this.ed?.crop) return;
      e.preventDefault();
      const [px, py] = local(e);
      zoomAt(e.deltaY < 0 ? 1.08 : 1 / 1.08, px, py);
    }, { passive: false });
    ed0.addEventListener('keydown', e => {
      if (!e.target.closest('.crop-frame') || !this.ed?.crop) return;
      const c = this.ed.crop, step = e.shiftKey ? 20 : 4;
      const d = { ArrowLeft: [-step, 0], ArrowRight: [step, 0], ArrowUp: [0, -step], ArrowDown: [0, step] }[e.key];
      if (d) { e.preventDefault(); c.x += d[0]; c.y += d[1]; this.placeCrop(); }
      else if (e.key === '+' || e.key === '=') zoomAt(1.08, this.cropFrame().w / 2, this.cropFrame().h / 2);
      else if (e.key === '-') zoomAt(1 / 1.08, this.cropFrame().w / 2, this.cropFrame().h / 2);
    });
  }

  async useCrop(b) {
    const ed = this.ed, c = ed.crop;
    if (!c) return;
    if (this.hasLabel() && !await requester({ title: 'Replace the label', ok: 'Replace', okTip: 'Save the cropped picture as the label.',
      text: `Replace ${ed.c.name}'s label with this picture?` })) return;
    b.busy = true;
    try {
      const blob = await renderCrop(c.img, c, this.cropFrame().w);
      await putPicture(ed.id, blob);
      await putPicture(ed.id, await makeThumb(await loadImage(blob)), { thumb: true });
      toast(`${ed.c.name}'s label is saved.`);
      this.dropCrop();
      await this.load();
      ed.tab = 'upload';
      this.drawWays();
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  // ---------------------------------------------------------------- printing
  openPrint() {
    const box = this.$('.lbl-printbox');
    box.hidden = !box.hidden;
    if (box.hidden) return;
    this.pr = this.pr || { which: this.sel.size ? 'sel' : 'all', qty: {}, start: 0, off: store.get(OFFSET_KEY, { x: 0, y: 0 }) };
    this.drawPrint();
    box.scrollIntoView({ block: 'nearest' });
  }

  printList() {
    const all = (this.colls || []).filter(c => c.label);
    return this.pr?.which === 'sel' ? all.filter(c => this.sel.has(c.id)) : all;
  }

  drawPrint() {
    const box = this.$('.lbl-printbox');
    if (!this.pr || box.hidden) return;
    const pr = this.pr, list = this.printList();
    const nSel = (this.colls || []).filter(c => c.label && this.sel.has(c.id)).length;
    const total = list.reduce((n, c) => n + (pr.qty[c.id] ?? 1), 0);
    const sheets = Math.ceil((pr.start + total) / 12) || 0;
    box.innerHTML = `<div class="detail-head"><h2>${icon('label')} Print labels</h2>
        <button type="button" class="btn p-close" data-tip="Close the print settings." aria-label="Close">×</button></div>
      <div class="lbl-print">
        <fieldset class="prop"><legend>Which labels</legend>
          <label><input type="radio" name="p-which" value="sel" ${pr.which === 'sel' ? 'checked' : ''}
            data-tip="Print only the selected collections' labels."> The selected ones (${nSel})</label>
          <label><input type="radio" name="p-which" value="all" ${pr.which === 'all' ? 'checked' : ''}
            data-tip="Print the label of every collection that has one."> All with a label (${(this.colls || []).filter(c => c.label).length})</label>
          <ul class="p-qty">${list.map(c => `<li><span>${esc(c.name)}</span>
            <input type="number" class="p-n" data-id="${esc(c.id)}" min="0" max="12" step="1" value="${pr.qty[c.id] ?? 1}" aria-label="Copies of ${esc(c.name)}"
              data-tip="How many of this label to print (for reprints)."></li>`).join('') || '<li class="muted">No labels to print.</li>'}</ul>
        </fieldset>
        <fieldset class="prop"><legend>First label on the sheet</legend>
          <p class="muted">On a part-used sheet, click the first label still there.</p>
          <div class="p-sheet" role="group" aria-label="Start position">${Array.from({ length: 12 }, (_, i) =>
            `<button type="button" class="p-pos" data-i="${i}" aria-pressed="${i === pr.start}" data-tip="Start printing at label ${i + 1} (row ${Math.floor(i / 3) + 1}, column ${i % 3 + 1}); the ones before it are left alone."
              ${i < pr.start ? 'data-used' : ''}>${i + 1}</button>`).join('')}</div>
        </fieldset>
        <fieldset class="prop"><legend>Printer adjustment</legend>
          <p class="muted">If labels print off-centre, move them here (kept in this browser).</p>
          <label class="inline-field">Right <input type="number" class="p-x" min="-5" max="5" step="0.1" value="${pr.off.x}"
            data-tip="Move everything right (or left, below zero), in millimetres."> mm</label>
          <label class="inline-field">Down <input type="number" class="p-y" min="-5" max="5" step="0.1" value="${pr.off.y}"
            data-tip="Move everything down (or up, below zero), in millimetres."> mm</label>
        </fieldset>
      </div>
      <p class="muted">${total} ${total === 1 ? 'label' : 'labels'} on ${sheets} ${sheets === 1 ? 'sheet' : 'sheets'}.
        In the print window choose <strong>Actual size / 100 %</strong> and turn off "Fit to page".</p>
      <div class="p-progress" aria-live="polite"></div>
      <div class="btn-row">
        <ard-button class="p-go" icon="label" tip="Print the labels at their true size on Avery L7164 sheets." ${total ? '' : 'disabled why="Choose at least one label first."'}>Print</ard-button>
        <ard-button class="p-test" tip="Print outlines and fold lines only, on plain paper: hold it against a label sheet to the light to check the alignment.">Print test sheet</ard-button>
      </div>`;
  }

  printInput(e) {
    const pr = this.pr, t = e.target;
    if (!pr) return;
    if (t.name === 'p-which') { pr.which = t.value; return this.drawPrint(); }
    if (t.classList.contains('p-n')) { pr.qty[t.dataset.id] = Math.max(0, Math.min(12, Math.round(Number(t.value) || 0))); if (e.type === 'change') this.drawPrint(); return; }
    if (t.classList.contains('p-x') || t.classList.contains('p-y')) {
      const v = Math.max(-5, Math.min(5, Number(t.value) || 0));
      pr.off[t.classList.contains('p-x') ? 'x' : 'y'] = Math.round(v * 10) / 10;
      store.set(OFFSET_KEY, pr.off);
    }
  }

  printClick(e) {
    if (e.target.closest('.p-close')) { this.$('.lbl-printbox').hidden = true; return; }
    const pos = e.target.closest('.p-pos');
    if (pos) { this.pr.start = Number(pos.dataset.i); return this.drawPrint(); }
    const b = e.target.closest('ard-button');
    if (b?.classList.contains('p-go')) this.print(false, b);
    if (b?.classList.contains('p-test')) this.print(true, b);
  }

  // Builds the sheets (each label an <img> at 63.5 × 72 mm), waits until every picture has loaded,
  // then opens the browser's print window. css/print.css holds the page geometry.
  async print(test, b) {
    const pr = this.pr;
    const items = [];
    if (!test) for (const c of this.printList()) for (let i = 0; i < (pr.qty[c.id] ?? 1); i++) items.push(c);
    const slots = test ? 12 : pr.start + items.length;
    const nSheets = Math.max(1, Math.ceil(slots / 12));
    document.getElementById('print-sheets')?.remove();
    const host = document.createElement('div');  // tip-ok: the print layout, never on screen
    host.id = 'print-sheets';
    host.style.setProperty('--dx', `${pr.off.x}mm`);
    host.style.setProperty('--dy', `${pr.off.y}mm`);
    const urls = new Map();
    let html = '';
    for (let s = 0; s < nSheets; s++) {
      html += '<div class="lbl-sheet">';
      for (let i = 0; i < 12; i++) {
        const k = s * 12 + i, c = test ? null : items[k - pr.start];
        if (!test && !c) continue;
        if (c && !urls.has(c.id)) urls.set(c.id, labelUrl(c.id, c.labelEtag));
        html += `<div class="lbl-box${test ? ' test' : ''}" style="--c:${i % SHEET.cols};--r:${Math.floor(i / SHEET.cols)}">
          ${c ? `<img alt="" src="${esc(urls.get(c.id))}">` : `<i class="tf" style="top:${LABEL.fold1 / LABEL.h * 100}%"></i><i class="tf" style="top:${LABEL.fold2 / LABEL.h * 100}%"></i><span>${i + 1}</span>`}</div>`;
      }
      html += '</div>';
    }
    host.innerHTML = html;
    document.body.append(host);
    const prog = this.$('.p-progress');
    const imgs = [...host.querySelectorAll('img')];
    b.busy = true;
    let loaded = 0, failed = 0;
    const show = () => { if (prog) prog.textContent = imgs.length ? `Loading the labels from the drive: ${loaded} of ${imgs.length}…` : ''; };
    show();
    await Promise.all(imgs.map(img => img.decode().then(() => { loaded++; show(); }, () => { failed++; loaded++; show(); })));
    b.busy = false;
    if (prog) prog.textContent = failed ? `${failed} ${failed === 1 ? 'label' : 'labels'} couldn't be loaded and will be blank.` : '';
    document.documentElement.classList.add('printing-labels');
    const done = () => {
      document.documentElement.classList.remove('printing-labels');
      host.remove();
      window.removeEventListener('afterprint', done);
    };
    window.addEventListener('afterprint', done);
    window.print();
    // Some browsers return from print() before afterprint; the layout goes on the next print anyway.
  }
}
