// Trashcan: disks and collections deleted from the library. Put them back, or empty it to free
// the space their files take. Refetched whenever the library changes (library.rev).
import Page from './page.js';
import { esc, formatBytes, icon, requester, timeAgo, toast } from '../core/ui.js';

const when = t => (t && t !== 'unknown' ? timeAgo(t) : 'a while ago');

export default class TrashPage extends Page {
  render(root) {
    root.innerHTML = `
      <p class="muted">Deleted disks and collections wait here until you empty the Trashcan. A collection with a disk
        in here can't go into the drive until you put the disk back or take it out of the collection.</p>
      <div class="btn-row">
        <ard-button class="restore" icon="cycle" tip="Put the selected disks and collections back where they were.">Put back</ard-button>
        <ard-button class="empty" icon="trashcan" danger tip="Delete everything in the Trashcan for good, to free the space it takes.">Empty Trashcan</ard-button>
      </div>
      <p class="trash-summary" aria-live="polite"></p>
      <ard-table class="items" filter-tip="Type part of a name to show only matching items."></ard-table>
      <ard-empty class="none" icon="trashcan" text="The Trashcan is empty." hint="Disks and collections you delete wait here, so you can put them back." hidden></ard-empty>`;
    this.root = root;
    const $ = s => root.querySelector(s);
    this.$ = $;
    const t = $('.items');
    t.columns = [
      { key: 'name', label: 'Name', tip: 'Sort by name. Click again to reverse.',
        render: r => `<span class="fname">${icon(r.kind === 'disk' ? 'disk' : 'drawer', 'icon small')}${esc(r.name)}</span>`
          + (r.kind === 'coll' ? ' <span class="badge" data-tip="A collection: a group of disks.">collection</span>' : '') },
      { key: 'trashed', label: 'Deleted', tip: 'Sort by when it was deleted. Click again to reverse.',
        render: r => esc(when(r.trashed)), sort: (a, b) => String(a.trashed).localeCompare(String(b.trashed)) },
      { key: 'what', label: 'Details', tip: 'Sort by details. Click again to reverse.', render: r => esc(r.what) },
    ];
    t.rowKey = r => `${r.kind}/${r.id}`;
    t.addEventListener('select', () => this.drawButtons());
    t.addEventListener('activate', e => this.restore([e.detail.row]));
    $('.restore').addEventListener('click', () => this.restore(t.selected));
    $('.empty').addEventListener('click', () => this.empty());
  }

  onShow() {
    this.watch('library.rev', () => this.load());
    this.load();
  }

  async load() {
    const seq = (this.seq = (this.seq || 0) + 1);
    let r;
    try {
      r = await this.api.get('/api/trash');
    } catch (e) {
      if (seq === this.seq) this.$('.trash-summary').textContent = e.message;
      return;
    }
    if (seq !== this.seq) return;
    this.data = r;
    const rows = [
      ...r.collections.map(c => ({ kind: 'coll', id: c.id, name: c.name, trashed: c.trashed,
        what: `${c.count} ${c.count === 1 ? 'disk' : 'disks'}` })),
      ...r.disks.map(d => ({ kind: 'disk', id: d.id, name: d.name, trashed: d.trashed,
        what: [d.volume, d.bytes ? formatBytes(d.bytes) : '', d.inSets ? `in ${d.inSets} ${d.inSets === 1 ? 'collection' : 'collections'}` : '']
          .filter(Boolean).join(', ') })),
    ];
    const t = this.$('.items');
    t.rows = rows;
    t.hidden = !rows.length;
    this.$('.none').hidden = !!rows.length;
    this.$('.trash-summary').textContent = rows.length
      ? `${this.count(r)}, taking ${formatBytes(r.bytes)}.` : '';
    this.drawButtons();
  }

  count(r) {
    const parts = [];
    if (r.disks.length) parts.push(`${r.disks.length} ${r.disks.length === 1 ? 'disk' : 'disks'}`);
    if (r.collections.length) parts.push(`${r.collections.length} ${r.collections.length === 1 ? 'collection' : 'collections'}`);
    return parts.join(' and ');
  }

  drawButtons() {
    const sel = this.$('.items').selected;
    const restore = this.$('.restore');
    restore.disabled = !sel.length;
    restore.setAttribute('why', 'Select the disks or collections to put back first.');
    const empty = this.$('.empty');
    empty.disabled = !this.data?.count;
    empty.setAttribute('why', 'The Trashcan is already empty.');
  }

  async restore(rows) {
    if (!rows?.length) return;
    const b = this.$('.restore');
    b.busy = true;
    let ok = 0;
    try {
      // Disks first, so a collection put back with them can go into the drive at once.
      for (const r of [...rows].sort((a, c) => (a.kind === 'disk' ? 0 : 1) - (c.kind === 'disk' ? 0 : 1))) {
        try {
          await this.api.post(`/api/trash/${r.kind}/${encodeURIComponent(r.id)}/restore`, {});
          ok++;
        } catch (e) {
          toast(e.message, { level: 'error' });
        }
      }
      if (ok) toast(ok === 1 ? `${rows[0].name} is back.` : `${ok} items are back.`);
    } finally {
      b.busy = false;
      this.load();
    }
  }

  async empty() {
    const r = this.data;
    if (!r?.count) return;
    const go = await requester({
      title: 'Empty Trashcan', danger: true, ok: 'Empty', okTip: 'Delete everything in the Trashcan for good.',
      cancelTip: 'Keep everything in the Trashcan.',
      text: `Delete ${this.count(r)} for good? This frees ${formatBytes(r.bytes)}. They can't be put back afterwards.`,
    });
    if (!go) return;
    const b = this.$('.empty');
    b.busy = true;
    try {
      const res = await this.api.post('/api/trash/empty', {}, { timeout: 60000 });
      toast(res.message, { level: res.problems?.length ? 'error' : 'info' });
      for (const p of res.problems || []) toast(p, { level: 'error' });
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
      this.load();
    }
  }
}
