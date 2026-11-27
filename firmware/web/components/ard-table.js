// <ard-table filter-tip="Type part of a name to show only matching disks."></ard-table>
//   t.columns = [{key, label, tip, sort: (a, b) => ..., render: row => 'html', width}]
//   t.rows = [...]; t.rowKey = row => row.id; t.selected -> [rows]
// A sortable, filterable list. Click a header to sort (again to reverse). Rows: click to select,
// Ctrl/Cmd+click to add, Shift+click for a range; arrow keys move, Space selects, Enter opens
// ('activate'). 'select' fires when the selection changes. Past 200 rows only the visible rows
// are drawn (virtual scrolling), so thousands of disks stay quick. With a filter-tip attribute
// it shows a filter field.
import { esc } from '../core/ui.js';

const VIRTUAL_AFTER = 200;

class ArdTable extends HTMLElement {
  constructor() {
    super();
    this._columns = [];
    this._rows = [];
    this._view = [];
    this._sel = new Set();
    this._anchor = -1;
    this._focus = 0;
    this._sort = null;  // {key, dir}
    this._filter = '';
    this.rowKey = r => r.id ?? JSON.stringify(r);
  }

  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const ft = this.getAttribute('filter-tip');
    this.innerHTML = `${ft ? `<search class="table-filter"><input type="search" data-tip="${esc(ft)}" placeholder="Filter" aria-label="Filter"><span class="table-count"></span></search>` : ''}
      <div class="table-scroll"><table role="grid" aria-multiselectable="true"><thead></thead><tbody></tbody></table></div>`;
    this._scroll = this.querySelector('.table-scroll');
    this._scroll.addEventListener('scroll', () => { if (this._view.length > VIRTUAL_AFTER) this._body(); }, { passive: true });
    this.querySelector('input[type=search]')?.addEventListener('input', e => { this._filter = e.target.value.trim().toLowerCase(); this._apply(); });
    const tbody = this.querySelector('tbody');
    tbody.addEventListener('click', e => this._click(e));
    tbody.addEventListener('dblclick', e => { const i = this._indexOf(e.target); if (i >= 0) this._activate(i); });
    tbody.addEventListener('keydown', e => this._key(e));
    this.querySelector('thead').addEventListener('click', e => {
      const th = e.target.closest('th[data-key]');
      if (!th) return;
      const key = th.dataset.key;
      this._sort = this._sort?.key === key ? { key, dir: -this._sort.dir } : { key, dir: 1 };
      this._apply();
    });
    this._head();
    this._apply();
  }

  set columns(c) { this._columns = c || []; if (this._ready) { this._head(); this._apply(); } }
  get columns() { return this._columns; }
  set rows(r) {
    this._rows = r || [];
    const keys = new Set(this._rows.map(this.rowKey));
    for (const k of [...this._sel]) if (!keys.has(k)) this._sel.delete(k);
    if (this._ready) this._apply();
  }
  get rows() { return this._rows; }
  get selected() { return this._rows.filter(r => this._sel.has(this.rowKey(r))); }
  clearSelection() { this._sel.clear(); this._body(); this._emitSelect(); }

  _head() {
    this.querySelector('thead').innerHTML = `<tr>${this._columns.map(c => {
      const s = this._sort?.key === c.key ? (this._sort.dir > 0 ? 'ascending' : 'descending') : 'none';
      return `<th data-key="${esc(c.key)}" aria-sort="${s}" ${c.width ? `style="width:${esc(c.width)}"` : ''}>
        <button type="button" data-tip="${esc(c.tip || `Sort by ${c.label.toLowerCase()}. Click again to reverse.`)}">${esc(c.label)}</button></th>`;
    }).join('')}</tr>`;
  }

  _apply() {
    let v = this._rows;
    if (this._filter) {
      v = v.filter(r => this._columns.some(c => String(c.text ? c.text(r) : r[c.key] ?? '').toLowerCase().includes(this._filter)));
    }
    if (this._sort) {
      const c = this._columns.find(x => x.key === this._sort.key);
      const cmp = c?.sort || ((a, b) => {
        const x = a[this._sort.key], y = b[this._sort.key];
        return typeof x === 'number' && typeof y === 'number' ? x - y
          : String(x ?? '').localeCompare(String(y ?? ''), undefined, { numeric: true, sensitivity: 'base' });
      });
      v = [...v].sort((a, b) => cmp(a, b) * this._sort.dir);
    }
    this._view = v;
    this._focus = Math.min(this._focus, Math.max(0, v.length - 1));
    const n = this.querySelector('.table-count');
    if (n) n.textContent = this._filter ? `${v.length} of ${this._rows.length}` : `${this._rows.length}`;
    this._head();
    this._body();
  }

  _rowHeight() {
    return this._rh || (this._rh = parseFloat(getComputedStyle(this).getPropertyValue('--row')) || 24);
  }

  _body() {
    const tbody = this.querySelector('tbody');
    const v = this._view, cols = this._columns.length || 1;
    let from = 0, to = v.length;
    if (v.length > VIRTUAL_AFTER) {
      const rh = this._rowHeight(), top = this._scroll.scrollTop, h = this._scroll.clientHeight || 600;
      from = Math.max(0, Math.floor(top / rh) - 20);
      to = Math.min(v.length, Math.ceil((top + h) / rh) + 20);
    }
    const rh = this._rowHeight();
    const pad = n => (n > 0 ? `<tr class="spacer" aria-hidden="true"><td colspan="${cols}" style="height:${n * rh}px"></td></tr>` : '');
    let html = pad(from);
    for (let i = from; i < to; i++) {
      const r = v[i];
      const sel = this._sel.has(this.rowKey(r));
      html += `<tr data-i="${i}" aria-selected="${sel}" tabindex="${i === this._focus ? 0 : -1}" aria-rowindex="${i + 2}">${
        this._columns.map(c => `<td>${c.render ? c.render(r) : esc(r[c.key] ?? '')}</td>`).join('')}</tr>`;
    }
    html += pad(v.length - to);
    tbody.innerHTML = html;
  }

  _indexOf(t) { const tr = t.closest?.('tr[data-i]'); return tr ? Number(tr.dataset.i) : -1; }

  _click(e) {
    const i = this._indexOf(e.target);
    if (i < 0 || e.target.closest('a, button, input, ard-button')) return;
    const key = this.rowKey(this._view[i]);
    if (e.shiftKey && this._anchor >= 0) {
      if (!(e.ctrlKey || e.metaKey)) this._sel.clear();
      const [a, b] = [Math.min(this._anchor, i), Math.max(this._anchor, i)];
      for (let k = a; k <= b; k++) this._sel.add(this.rowKey(this._view[k]));
    } else if (e.ctrlKey || e.metaKey) {
      this._sel.has(key) ? this._sel.delete(key) : this._sel.add(key);
      this._anchor = i;
    } else {
      this._sel.clear();
      this._sel.add(key);
      this._anchor = i;
    }
    this._focus = i;
    this._body();
    this.querySelector(`tr[data-i="${i}"]`)?.focus({ preventScroll: true });
    this._emitSelect();
  }

  _key(e) {
    const n = this._view.length;
    if (!n) return;
    const move = { ArrowDown: 1, ArrowUp: -1, PageDown: 10, PageUp: -10 }[e.key] ??
      (e.key === 'Home' ? -n : e.key === 'End' ? n : 0);
    if (move) {
      e.preventDefault();
      this._focus = Math.max(0, Math.min(n - 1, this._focus + move));
      if (e.shiftKey) {
        if (this._anchor < 0) this._anchor = this._focus;
        this._sel.clear();
        const [a, b] = [Math.min(this._anchor, this._focus), Math.max(this._anchor, this._focus)];
        for (let k = a; k <= b; k++) this._sel.add(this.rowKey(this._view[k]));
        this._emitSelect();
      }
      const rh = this._rowHeight();
      const top = this._focus * rh;
      if (top < this._scroll.scrollTop + rh) this._scroll.scrollTop = Math.max(0, top - rh);
      else if (top > this._scroll.scrollTop + this._scroll.clientHeight - 2 * rh) this._scroll.scrollTop = top - this._scroll.clientHeight + 2 * rh;
      this._body();
      this.querySelector(`tr[data-i="${this._focus}"]`)?.focus({ preventScroll: true });
    } else if (e.key === ' ') {
      e.preventDefault();
      const key = this.rowKey(this._view[this._focus]);
      this._sel.has(key) ? this._sel.delete(key) : this._sel.add(key);
      this._anchor = this._focus;
      this._body();
      this.querySelector(`tr[data-i="${this._focus}"]`)?.focus({ preventScroll: true });
      this._emitSelect();
    } else if (e.key === 'Enter') {
      this._activate(this._focus);
    } else if ((e.ctrlKey || e.metaKey) && e.key === 'a') {
      e.preventDefault();
      for (const r of this._view) this._sel.add(this.rowKey(r));
      this._body();
      this._emitSelect();
    }
  }

  _activate(i) { this.dispatchEvent(new CustomEvent('activate', { detail: { row: this._view[i] }, bubbles: true })); }
  _emitSelect() { this.dispatchEvent(new CustomEvent('select', { detail: { rows: this.selected }, bubbles: true })); }
}

customElements.get('ard-table') || customElements.define('ard-table', ArdTable);
