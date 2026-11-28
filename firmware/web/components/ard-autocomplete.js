// <ard-autocomplete tip="Type a title to look it up in the catalogue." placeholder="Title" value="..."></ard-autocomplete>
// A text field that offers catalogue titles as you type (debounced, the folded query to
// GET /api/catalogue/search): each with its year, publisher and type. Arrow keys move, Enter or a
// click picks: 'pick' fires with detail {title: {id, name, year, publisher, type, disks}}. Typing
// fires 'input' as a normal field does; el.value is the text. Without the catalogue it is a plain
// text field.
import { esc, debounce } from '../core/ui.js';
import { search, catalogueOn } from '../core/catalogue.js';

let nextId = 1;

class ArdAutocomplete extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const id = `ac-${nextId++}`;
    this.innerHTML = `<input type="text" role="combobox" aria-autocomplete="list" aria-expanded="false" aria-controls="${id}"
        autocomplete="off" spellcheck="false" data-tip="${esc(this.getAttribute('tip') || 'Type to find a title in the catalogue.')}"
        placeholder="${esc(this.getAttribute('placeholder') || '')}" value="${esc(this.getAttribute('value') || '')}">
      <ul class="ac-list" id="${id}" role="listbox" hidden></ul>`;
    this.input = this.querySelector('input');
    this.list = this.querySelector('ul');
    this.results = [];
    this.active = -1;
    const run = debounce(() => this._search(), 150);
    this.input.addEventListener('input', () => { if (catalogueOn()) run(); });
    this.input.addEventListener('keydown', e => this._key(e));
    this.input.addEventListener('blur', () => setTimeout(() => this._close(), 150));
    this.list.addEventListener('mousedown', e => e.preventDefault());  // keep the focus in the field
    this.list.addEventListener('click', e => {
      const li = e.target.closest('li[data-i]');
      if (li) this._pick(Number(li.dataset.i));
    });
  }

  get value() { return this.input ? this.input.value : this.getAttribute('value') || ''; }
  set value(v) { if (this.input) this.input.value = v ?? ''; else this.setAttribute('value', v ?? ''); }
  focus() { this.input?.focus(); }
  /** Runs a search now for this text (e.g. a file name), showing the list. */
  suggest(text) { this.value = text; this._search(); this.input.focus(); }

  async _search() {
    const q = this.input.value;
    const seq = (this._seq = (this._seq || 0) + 1);
    let r = [];
    try { r = await search(q, 10); } catch { r = []; }
    if (seq !== this._seq) return;
    this.results = r;
    this.active = r.length ? 0 : -1;
    this._draw();
  }

  _draw() {
    const r = this.results;
    this.list.hidden = !r.length;
    this.input.setAttribute('aria-expanded', String(!!r.length));
    this.list.innerHTML = r.map((t, i) => `<li role="option" data-i="${i}" id="${this.list.id}-${i}" aria-selected="${i === this.active}">
      <span class="ac-name">${esc(t.name)}</span>
      <span class="ac-meta">${esc([t.type, t.year, t.publisher].filter(Boolean).join(' · '))}${t.disks ? ` · ${t.disks} ${t.disks === 1 ? 'disk' : 'disks'}` : ''}</span></li>`).join('');
    if (this.active >= 0) this.input.setAttribute('aria-activedescendant', `${this.list.id}-${this.active}`);
    else this.input.removeAttribute('aria-activedescendant');
  }

  _key(e) {
    if (this.list.hidden) return;
    if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
      e.preventDefault();
      const n = this.results.length;
      this.active = (this.active + (e.key === 'ArrowDown' ? 1 : -1) + n) % n;
      this._draw();
      this.list.children[this.active]?.scrollIntoView({ block: 'nearest' });
    } else if (e.key === 'Enter' && this.active >= 0) {
      e.preventDefault();
      this._pick(this.active);
    } else if (e.key === 'Escape') {
      e.stopPropagation();
      this._close();
    }
  }

  _pick(i) {
    const t = this.results[i];
    if (!t) return;
    this.input.value = t.name;
    this._close();
    this.dispatchEvent(new CustomEvent('pick', { detail: { title: t }, bubbles: true }));
  }

  _close() {
    this.results = [];
    this.active = -1;
    if (this.list) this._draw();
  }
}

customElements.get('ard-autocomplete') || customElements.define('ard-autocomplete', ArdAutocomplete);
