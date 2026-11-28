// RFID Tags: the tag reader live, linking the tag in a new printed floppy to a collection (a
// wizard: put it on the drive, choose the collection and disk, save), and the tags linked so far.
// Paths: /rfid, /rfid/link (wait for a tag), /rfid/link/<uid>, /rfid/link?coll=<id> (that
// collection chosen). docs/web-api.md "RFID".
import Page from './page.js';
import { navigate } from '../core/router.js';
import { esc, icon, requester, timeAgo, toast } from '../core/ui.js';
import { fold } from '../core/fold.js';

const WIRING = [['SDA (SS)', 'GPIO 4'], ['SCK', 'GPIO 5'], ['MOSI', 'GPIO 6'], ['MISO', 'GPIO 7'], ['IRQ', 'GPIO 15 (not needed)'],
  ['RST', 'GPIO 16'], ['3.3V', '3.3 V (never 5 V)'], ['GND', 'GND']];

const cut = (s, n) => [...s].slice(0, n).join('');

export default class RfidPage extends Page {
  render(root) {
    root.innerHTML = `
      <section class="rfid-reader" aria-label="The tag reader">
        <p class="rfid-status"><span class="light" aria-hidden="true"></span><strong class="st-text">…</strong> <span class="muted st-chip"></span></p>
        <div class="tag-card" data-state="none" aria-live="polite" data-tip="The tag on the reader now, and what it puts in the drive.">
          ${icon('tag')}<div class="tc-text"><strong class="tc-main">No tag on the reader</strong><span class="tc-sub muted"></span></div>
        </div>
        <p class="muted">Lay the printed floppy flat on the drive, over the reader. Its collection goes in after a moment;
          take the floppy away and the disk comes out again (Settings, RFID tags).</p>
        <div class="rfid-wiring note" hidden></div>
      </section>
      <section class="rfid-link detail" hidden aria-label="Link a tag"></section>
      <section class="rfid-tags">
        <h3>Linked tags</h3>
        <div class="btn-row">
          <ard-button class="link-new" icon="tag" tip="Link the tag in a new printed floppy to a collection.">Link a new tag…</ard-button>
          <ard-button class="change" tip="Link the selected tag to another collection or disk.">Change…</ard-button>
          <ard-button class="forget" icon="trashcan" danger tip="Make the drive forget the selected tag. Putting it on the drive then does nothing.">Forget</ard-button>
        </div>
        <ard-table class="tags" filter-tip="Type part of a nickname, tag ID or collection to show only matching tags."></ard-table>
        <ard-empty class="none" icon="tag" text="No tags are linked yet." hint="Give each printed floppy a tag (an NTAG sticker or a MIFARE card), then link it here."
          action="Link a new tag…" action-tip="Link the tag in a new printed floppy to a collection." hidden></ard-empty>
      </section>`;
    const $ = s => root.querySelector(s);
    this.$ = $;
    const t = $('.tags');
    t.columns = [
      { key: 'nickname', label: 'Nickname', tip: 'Sort by nickname. Click again to reverse.', render: r => esc(r.nickname || '—') },
      { key: 'uid', label: 'Tag ID', tip: 'Sort by tag ID. Click again to reverse.', render: r => `<code>${esc(r.uid)}</code>` },
      { key: 'collName', label: 'Collection', tip: 'Sort by collection. Click again to reverse.',
        render: r => esc(r.collName || r.coll) + (r.trashed ? ' <span class="badge warn" data-tip="The collection is in the Trashcan: the tag does nothing until you put it back.">in the Trashcan</span>' : '') },
      { key: 'disk', label: 'Disk', tip: 'Sort by disk. Click again to reverse.', render: r => (r.of > 1 ? `${r.disk} of ${r.of}` : String(r.disk)) },
      { key: 'lastSeen', label: 'Last seen', tip: 'Sort by when the tag was last on the drive. Click again to reverse.',
        render: r => esc(r.lastSeen ? timeAgo(r.lastSeen) : 'not yet'), sort: (a, b) => String(a.lastSeen).localeCompare(String(b.lastSeen)) },
    ];
    t.rowKey = r => r.uid;
    t.addEventListener('select', () => this.drawButtons());
    t.addEventListener('activate', e => this.startLink({ uid: e.detail.row.uid, change: true }));
    $('.link-new').addEventListener('click', () => this.startLink({}));
    $('.none').addEventListener('action', () => this.startLink({}));
    $('.change').addEventListener('click', () => { const r = t.selected[0]; if (r) this.startLink({ uid: r.uid, change: true }); });
    $('.forget').addEventListener('click', () => this.forget(t.selected));
    const box = $('.rfid-link');
    box.addEventListener('click', e => this.wizClick(e));
    box.addEventListener('input', e => this.wizInput(e));
    box.addEventListener('change', e => this.wizInput(e));
  }

  onShow(params) {
    this.lastUid = undefined;
    this.watch('rfid', r => this.drawReader(r));
    this.watch('library.rev', () => this.load(), { now: false });
    this.closeWizard();
    // The tag list first, so the wizard knows whether a tag is linked already.
    this.load().then(() => {
      if (params?.[0] === 'link') this.startLink({ uid: params[1] || '', coll: params.query?.get('coll') || '' });
    });
  }

  onHide() { this.wiz = null; }

  async load() {
    const seq = (this.seq = (this.seq || 0) + 1);
    try {
      const [t, c] = await Promise.all([this.api.get('/api/tags'), this.api.get('/api/collections')]);
      if (seq !== this.seq) return;
      this.tags = t.tags;
      this.colls = c.collections;
    } catch (e) {
      if (seq === this.seq) toast(e.message, { level: 'error' });
      return;
    }
    const tbl = this.$('.tags');
    tbl.rows = this.tags;
    tbl.hidden = !this.tags.length;
    this.$('.none').hidden = !!this.tags.length;
    this.drawButtons();
    if (this.wiz?.step === 'choose') this.drawWizard();
  }

  drawButtons() {
    const n = this.$('.tags').selected.length;
    for (const [cls, why] of [['.change', 'Select a tag in the list first.'], ['.forget', 'Select the tags to forget first.']]) {
      const b = this.$(cls);
      b.disabled = cls === '.change' ? n !== 1 : !n;
      b.setAttribute('why', cls === '.change' && n > 1 ? 'Select only one tag to change.' : why);
    }
  }

  // ---------------------------------------------------------------- the reader
  drawReader(r) {
    this.r = r;
    const $ = this.$;
    const light = $('.light'), st = $('.st-text'), wiring = $('.rfid-wiring');
    const state = !r ? 'starting' : !r.enabled ? 'off' : r.reader.state;
    light.dataset.state = state;
    st.textContent = { ready: 'Ready', not_responding: 'Not responding', off: 'Turned off', starting: 'Starting…' }[state] || state;
    $('.st-chip').textContent = r?.reader.chip ? `${r.reader.chip} (${r.reader.version})` : '';
    const noReader = r && r.enabled && state === 'not_responding';
    wiring.hidden = !noReader;
    if (noReader) {
      wiring.innerHTML = `<p><strong>${r.reader.found ? 'The reader stopped answering.' : 'No reader found.'}</strong>
        The drive tries again every 5 seconds. Check the RC522 module's wiring:</p>
        <table class="wiring"><tbody>${WIRING.map(([a, b]) => `<tr><th scope="row">${esc(a)}</th><td>${esc(b)}</td></tr>`).join('')}</tbody></table>`;
    }
    if (r && !r.enabled) wiring.hidden = true;

    const card = $('.tag-card'), p = r?.present, m = p?.mapped;
    card.dataset.state = !p ? 'none' : m ? 'linked' : 'new';
    $('.tc-main').textContent = !p ? 'No tag on the reader' : m ? `${m.collName}${m.of > 1 ? ` — disk ${m.disk}` : ''}` : 'Not linked yet';
    $('.tc-sub').textContent = !p ? (r && !r.enabled ? 'Reading tags is turned off (Settings, RFID tags).' : 'Put a printed floppy on the drive.')
      : `${p.uid} · ${p.kind}${m?.nickname ? ` · ${m.nickname}` : ''}${m?.trashed ? ' · its collection is in the Trashcan' : ''}`;
    const uid = p?.uid || '';
    if (this.lastUid !== undefined && uid && uid !== this.lastUid) {
      card.classList.remove('arrived');
      void card.offsetWidth;  // restart the animation
      card.classList.add('arrived');
    }
    this.lastUid = uid;
    if (this.wiz?.step === 'wait' && uid) this.gotTag(uid);
  }

  // ---------------------------------------------------------------- the wizard
  closeWizard() {
    this.wiz = null;
    this.$('.rfid-link').hidden = true;
  }

  startLink({ uid = '', coll = '', change = false }) {
    this.wiz = { step: 'wait', uid: '', coll, disk: 1, nickname: '', nickTyped: false, change };
    if (uid) this.gotTag(uid.toUpperCase());
    else if (this.r?.present?.uid) this.gotTag(this.r.present.uid);
    else this.drawWizard();
    this.$('.rfid-link').scrollIntoView({ block: 'nearest' });
  }

  gotTag(uid) {
    const w = this.wiz;
    w.uid = uid;
    const old = this.tags?.find(t => t.uid === uid);
    w.old = old;
    if (old) {
      if (!w.coll) { w.coll = old.coll; w.disk = old.disk; }
      w.nickname = old.nickname;
      w.nickTyped = !!old.nickname;
    }
    w.step = old && !w.change ? 'confirm' : 'choose';
    this.drawWizard();
  }

  collById(id) { return this.colls?.find(c => c.id === id); }

  autoNick() {
    const w = this.wiz, c = this.collById(w.coll);
    if (!c || w.nickTyped) return;
    w.nickname = cut(c.count > 1 ? `${c.name} disk ${w.disk}` : c.name, 40);
  }

  drawWizard() {
    const w = this.wiz, box = this.$('.rfid-link');
    if (!w) { box.hidden = true; return; }
    box.hidden = false;
    const head = `<div class="detail-head"><h2>${icon('tag')} <span>${w.change ? 'Change a tag' : 'Link a new tag'}</span></h2>
      <button type="button" class="btn w-close" data-tip="Stop linking. Nothing is changed." aria-label="Close">×</button></div>`;
    if (w.step === 'wait') {
      box.innerHTML = `${head}<div class="wiz-wait"><span class="wait-tag" aria-hidden="true">${icon('tag')}</span>
        <p><strong>Put the new floppy on the drive.</strong><br><span class="muted">The page carries on by itself once the reader sees its tag.</span></p></div>
        <div class="btn-row"><ard-button class="w-cancel" tip="Stop linking. Nothing is changed.">Cancel</ard-button></div>`;
      return;
    }
    if (w.step === 'confirm') {
      const o = w.old;
      box.innerHTML = `${head}<p>This tag (<code>${esc(w.uid)}</code>) is linked to <strong>${esc(o.collName || o.coll)}</strong>${o.of > 1 ? `, disk ${o.disk}` : ''}. Change it?</p>
        <div class="btn-row"><ard-button class="w-change" tip="Link this tag to another collection or disk.">Change it</ard-button>
          <ard-button class="w-cancel" tip="Keep the tag as it is.">Keep it</ard-button></div>`;
      return;
    }
    if (w.step === 'done') {
      box.innerHTML = `${head}<p class="note"><strong>Done!</strong> Take the floppy away and put it back to try it.</p>
        <div class="btn-row"><ard-button class="w-another" icon="tag" tip="Link the tag in another printed floppy.">Link another</ard-button>
          <ard-button class="w-cancel" tip="Close the wizard.">Close</ard-button></div>`;
      return;
    }
    // choose
    const colls = this.colls || [];
    if (!w.coll && colls.length === 1) w.coll = colls[0].id;
    const c = this.collById(w.coll);
    if (c && w.disk > c.count) w.disk = c.count;
    this.autoNick();
    const q = w.q || '';
    const words = fold(q).split(' ').filter(Boolean);
    const shown = colls.filter(x => x.id === w.coll || words.every(wd => fold(`${x.name} ${x.title || ''}`).includes(wd)));
    box.innerHTML = `${head}
      <p>Tag <code>${esc(w.uid)}</code>${this.r?.present?.uid === w.uid ? ` (${esc(this.r.present.kind)})` : ''}.</p>
      <div class="d-fields">
        <label class="inline-field">Find <input type="search" class="w-q" value="${esc(q)}" placeholder="Search collections"
          data-tip="Type part of a collection's name to narrow the list below."></label>
        <label class="inline-field">Collection <span class="select-wrap"><select class="w-coll" data-tip="The collection this tag puts in the drive.">
          <option value="">Choose a collection…</option>
          ${shown.map(x => `<option value="${esc(x.id)}" ${x.id === w.coll ? 'selected' : ''}>${esc(x.name)} (${x.count} ${x.count === 1 ? 'disk' : 'disks'})</option>`).join('')}
        </select></span></label>
        <div class="btn-row"><ard-button class="w-newcoll" icon="drawer" tip="Make a new collection for this floppy (with the catalogue's help), then come back here.">New collection…</ard-button></div>
        <label class="inline-field">Disk <span class="select-wrap"><select class="w-disk" data-tip="Which disk goes in when this tag is put on the drive."
          ${c ? '' : 'disabled'}>${c ? Array.from({ length: c.count }, (_, i) => `<option value="${i + 1}" ${i + 1 === w.disk ? 'selected' : ''}>Disk ${i + 1}</option>`).join('') : '<option>—</option>'}
        </select></span></label>
        <p class="muted">Give each printed floppy of a 3-disk game its own tag, linked to disk 1, 2 and 3. The drive's button still changes disks.</p>
        <label class="inline-field">Nickname <input type="text" class="w-nick" maxlength="40" value="${esc(w.nickname)}"
          data-tip="A name for this tag in the list, such as the label on the printed floppy (at most 40 characters)."></label>
      </div>
      <p class="w-err field-error" hidden></p>
      <div class="btn-row d-actions">
        <ard-button class="w-save" icon="check" tip="Link the tag to this collection and disk." ${c ? '' : 'disabled why="Choose a collection first."'}>Save</ard-button>
        <ard-button class="w-cancel" tip="Stop linking. Nothing is changed.">Cancel</ard-button>
      </div>`;
  }

  wizInput(e) {
    const w = this.wiz;
    if (!w || w.step !== 'choose') return;
    const t = e.target;
    if (t.closest('.w-q') && e.type === 'input') {
      w.q = t.value;
      const pos = t.selectionStart;
      this.drawWizard();
      const q = this.$('.w-q');
      q.focus();
      q.setSelectionRange(pos, pos);
    } else if (t.closest('.w-coll') && e.type === 'change') {
      w.coll = t.value;
      w.disk = 1;
      this.drawWizard();
    } else if (t.closest('.w-disk') && e.type === 'change') {
      w.disk = Number(t.value) || 1;
      this.drawWizard();
    } else if (t.closest('.w-nick') && e.type === 'input') {
      w.nickname = t.value;
      w.nickTyped = !!t.value.trim();
    }
  }

  async wizClick(e) {
    const w = this.wiz;
    if (!w) return;
    if (e.target.closest('.w-close')) return this.endWizard();
    const b = e.target.closest('ard-button');
    if (!b) return;
    if (b.classList.contains('w-cancel')) return this.endWizard();
    if (b.classList.contains('w-change')) { w.step = 'choose'; w.change = true; return this.drawWizard(); }
    if (b.classList.contains('w-another')) return this.startLink({});
    if (b.classList.contains('w-newcoll')) return navigate(`/collections/new?link=${encodeURIComponent(w.uid)}`);
    if (b.classList.contains('w-save')) return this.save(b);
  }

  endWizard() {
    this.closeWizard();
    if (location.pathname.startsWith('/rfid/')) navigate('/rfid', { replace: true });
  }

  async save(b) {
    const w = this.wiz;
    b.busy = true;
    try {
      await this.api.put(`/api/tags/${encodeURIComponent(w.uid)}`, { coll: w.coll, disk: w.disk, nickname: w.nickname.trim() });
      w.step = 'done';
      this.drawWizard();
      this.load();
    } catch (err) {
      const p = this.$('.w-err');
      if (p) { p.textContent = err.message; p.hidden = false; }
    } finally {
      b.busy = false;
    }
  }

  // ---------------------------------------------------------------- the list
  async forget(rows) {
    if (!rows?.length) return;
    const one = rows.length === 1;
    if (!await requester({
      title: 'Forget tags', danger: true, ok: 'Forget', okTip: 'Make the drive forget the tags.', cancelTip: 'Keep the tags linked.',
      text: `Forget ${one ? `the tag ${rows[0].nickname || rows[0].uid}` : `${rows.length} tags`}? Putting ${one ? 'it' : 'them'} on the drive then does nothing until ${one ? "it's" : "they're"} linked again. The collections stay.`,
    })) return;
    for (const r of rows) {
      try { await this.api.del(`/api/tags/${encodeURIComponent(r.uid)}`); } catch (err) { toast(err.message, { level: 'error' }); }
    }
    toast(one ? 'The drive forgot the tag.' : `The drive forgot ${rows.length} tags.`);
    this.load();
  }
}
