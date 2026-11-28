// library-shared.js - requesters the Library and Collections pages share: choosing a catalogue
// title ("What's on this disk?"), choosing a collection, picking disks from the library, and the
// "Make collections?" offer after disks are added.
import * as api from '../core/api.js';
import { esc, icon, requester, toast } from '../core/ui.js';
import { catalogueOn, describe } from '../core/catalogue.js';
import { proposeCollections, missingText, cleanCollName } from '../core/uploads.js';
import '../components/ard-autocomplete.js';

const lastDialog = () => document.querySelector('dialog.requester:last-of-type');

/**
 * "What's on this disk?": a title from the catalogue and the disk number.
 * text: what to search for first (the file name's title, then the volume name).
 * -> {id, name, disk, of} | 'none' (not in the catalogue) | null (cancelled)
 */
export async function chooseTitle({ text = '', disk = 0, of = 0, heading = "What's on this disk?", none = true } = {}) {
  let picked = null, chosenNone = false;
  const p = requester({
    title: heading, ok: 'Use this title', okTip: 'Link the disk to the title you chose.',
    cancelTip: 'Close this and change nothing.',
    html: `<p class="muted">Type part of the title. Cracked, trained and hacked copies don't match the catalogue by themselves, so they are chosen here.</p>
      <ard-autocomplete class="t-title" tip="Type part of the title: matching titles from the catalogue appear below. Pick one with the arrow keys and Enter, or a click." placeholder="Title"></ard-autocomplete>
      <p class="t-picked muted" aria-live="polite">No title chosen yet.</p>
      <label class="inline-field">Disk number <input type="number" class="t-disk" min="1" max="24" value="${disk || 1}"
        data-tip="Which disk of the title this is: 1 for the first."></label>
      ${none ? `<ard-button class="t-none" tip="This disk isn't in the catalogue (a home-made disk, say). The drive won't try to recognise it again.">Not in the catalogue</ard-button>` : ''}`,
  });
  const d = lastDialog();
  const ac = d.querySelector('.t-title'), info = d.querySelector('.t-picked'), dn = d.querySelector('.t-disk');
  const ok = d.querySelector('.req-ok');
  ok.disabled = true;
  ok.setAttribute('why', 'Choose a title first.');
  ac.addEventListener('pick', e => {
    picked = e.detail.title;
    info.textContent = `${describe(picked)}${picked.disks ? `: ${picked.disks} ${picked.disks === 1 ? 'disk' : 'disks'}` : ''}.`;
    ok.disabled = false;
    if (picked.disks && Number(dn.value) > picked.disks) dn.value = 1;
  });
  d.querySelector('.t-none')?.addEventListener('click', () => { chosenNone = true; d.close(); });
  requestAnimationFrame(() => { if (text) ac.suggest(text); else ac.focus(); });
  const go = await p;
  if (chosenNone) return 'none';
  if (!go || !picked) return null;
  const n = Math.max(1, Math.min(24, Number(dn.value) || 1));
  return { id: picked.id, name: picked.name, disk: n, of: picked.disks || of || 0 };
}

/** A collection from the list (not one in `exclude`). -> its id, or null. */
export async function pickCollection(collections, { title = 'Add to a collection', exclude = [] } = {}) {
  let chosen = null;
  const list = collections.filter(c => !exclude.includes(c.id)).map(c => `<button type="button" class="set-item" data-id="${esc(c.id)}"
      data-find="${esc(`${c.name} ${c.title}`.toLowerCase())}" data-tip="Add the disks to ${esc(c.name)}.">${icon('drawer', 'icon small')}
      <span>${esc(c.name)}${c.title && c.title !== c.name ? ` <span class="muted">${esc(c.title)}</span>` : ''}</span>
      <span class="muted">${c.count} ${c.count === 1 ? 'disk' : 'disks'}</span></button>`).join('');
  const p = requester({
    title, ok: 'Close', okTip: 'Close this list and change nothing.', cancel: null,
    html: `<search><input type="search" class="set-filter" placeholder="Search" aria-label="Search collections"
        data-tip="Type part of a name or title to show only matching collections."></search>
      <div class="set-list">${list || '<p class="muted">There are no collections yet.</p>'}</div>`,
  });
  const d = lastDialog();
  const filter = d.querySelector('.set-filter');
  filter.addEventListener('input', () => {
    const words = filter.value.trim().toLowerCase().split(/\s+/).filter(Boolean);
    for (const b of d.querySelectorAll('.set-item')) b.hidden = !words.every(w => b.dataset.find.includes(w));
  });
  d.querySelector('.set-list').addEventListener('click', e => {
    const b = e.target.closest('.set-item');
    if (!b) return;
    chosen = b.dataset.id;
    d.close();
  });
  requestAnimationFrame(() => filter.focus());
  await p;
  return chosen;
}

/** Disks from the library, several at once (a search and a tick per disk). -> [disk] (may be empty). */
export async function pickDisks(disks, { title = 'Add disks', exclude = [], max = 10 } = {}) {
  const rows = disks.filter(d => !exclude.includes(d.id)).map(d => `<label class="pick-row" data-find="${esc(`${d.name} ${d.title} ${d.volume}`.toLowerCase())}">
      <input type="checkbox" value="${esc(d.id)}" data-tip="Tick to add ${esc(d.name)}.">
      ${icon('disk', 'icon small')} <span>${esc(d.name)}${d.title && d.title !== d.name ? ` <span class="muted">${esc(d.title)}</span>` : ''}</span>
      <span class="muted">${esc(d.volume || '')}${d.missing ? ' · missing' : ''}${d.inSets && !d.system ? ' · in a collection: copied' : ''}</span></label>`).join('');
  const p = requester({
    title, ok: 'Add', okTip: 'Add the ticked disks.', cancelTip: 'Close this and add nothing.',
    html: `<search><input type="search" class="set-filter" placeholder="Search" aria-label="Search the library"
        data-tip="Type part of a name, title or volume to show only matching disks."></search>
      <div class="set-list pick-list">${rows || '<p class="muted">There are no other disks in the library.</p>'}</div>
      <p class="muted pick-count">At most ${max}.</p>
      <p class="muted">A disk already in another collection is copied for this one: each disk's file lives in its collection's folder.</p>`,
  });
  const d = lastDialog();
  const filter = d.querySelector('.set-filter'), count = d.querySelector('.pick-count');
  filter.addEventListener('input', () => {
    const words = filter.value.trim().toLowerCase().split(/\s+/).filter(Boolean);
    for (const r of d.querySelectorAll('.pick-row')) r.hidden = !words.every(w => r.dataset.find.includes(w));
  });
  d.querySelector('.pick-list').addEventListener('change', () => {
    const n = d.querySelectorAll('.pick-row input:checked').length;
    count.textContent = n > max ? `${n} ticked: a collection holds at most ${max} disks.` : `${n} ticked (at most ${max}).`;
  });
  requestAnimationFrame(() => filter.focus());
  if (!await p) return [];
  const ids = [...d.querySelectorAll('.pick-row input:checked')].map(i => i.value);
  return ids.map(id => disks.find(x => x.id === id)).filter(Boolean);
}

/**
 * "Make collections?" after disks were added. disks: [{id, name, catalogue, suggest}] (the new
 * disks). Fetches the library and the collections, proposes groups (core/uploads.js), lets the
 * user edit the names, the order and which to make, and creates them. Returns how many were made.
 */
export async function offerCollections(disks) {
  if (!disks.length) return 0;
  let library = [], collections = [];
  try {
    [library, collections] = await Promise.all([
      api.get('/api/disks').then(r => r.disks), api.get('/api/collections').then(r => r.collections)]);
  } catch { /* propose from the new disks alone */ }
  const { groups, singles } = proposeCollections(disks, { library, collections });
  if (!groups.length && !singles.length) return 0;
  const offerSingles = singles.length && (groups.length || singles.length <= 20);
  const one = groups.length === 0 && singles.length === 1;
  const groupHtml = (g, i) => `<fieldset class="prop" data-g="${i}">
      <legend><label><input type="checkbox" class="p-on" checked data-tip="Make this collection. Untick to skip it."> Make a collection</label></legend>
      <label class="inline-field">Name <input type="text" class="p-name" value="${esc(g.name)}" maxlength="64"
        data-tip="The collection's name: shown in lists and used on the drive's console. No commas."></label>
      ${g.catalogueId ? `<p class="muted">From the catalogue: ${esc(g.title)}</p>` : ''}
      <ol class="p-disks">${g.disks.map((x, k) => `<li data-id="${esc(x.id)}"><span>${esc(x.name)}${x.existing ? ' <span class="muted">(already in the library)</span>' : ''}</span>
        <button type="button" class="btn p-up" data-tip="Move this disk up: disk 1 goes in first." aria-label="Move up">▲</button>
        <button type="button" class="btn p-down" data-tip="Move this disk down." aria-label="Move down">▼</button></li>`).join('')}</ol>
      ${missingText(g) ? `<p class="note">${esc(missingText(g))}</p>` : ''}
    </fieldset>`;
  const singleHtml = (s, i) => `<label class="pick-row single" data-s="${i}"><input type="checkbox" class="s-on" ${one ? 'checked' : ''}
      data-tip="Make a collection of just this disk, so it can go into the drive and onto a tag.">
      Make a one-disk collection of <strong>${esc(s.name)}</strong></label>`;
  const p = requester({
    title: 'Make collections?', ok: 'Make them', okTip: 'Make the ticked collections.',
    cancel: 'Not now', cancelTip: 'Leave the disks without a collection. You can make collections later.',
    html: `${groups.length ? `<p>These disks look like they belong together:</p>${groups.map(groupHtml).join('')}` : ''}
      ${offerSingles ? `<div class="singles">${singles.map(singleHtml).join('')}</div>` : ''}`,
  });
  const d = lastDialog();
  d.querySelector('.req-body').addEventListener('click', e => {
    const b = e.target.closest('.p-up, .p-down');
    if (!b) return;
    const li = b.closest('li');
    if (b.classList.contains('p-up') && li.previousElementSibling) li.parentNode.insertBefore(li, li.previousElementSibling);
    else if (b.classList.contains('p-down') && li.nextElementSibling) li.parentNode.insertBefore(li.nextElementSibling, li);
    b.focus();
  });
  if (!await p) return 0;
  const make = [];
  for (const fs of d.querySelectorAll('fieldset.prop')) {
    if (!fs.querySelector('.p-on').checked) continue;
    const g = groups[Number(fs.dataset.g)];
    make.push({ name: cleanCollName(fs.querySelector('.p-name').value), title: g.title, catalogueId: g.catalogueId,
                disks: [...fs.querySelectorAll('.p-disks li')].map(li => li.dataset.id) });
  }
  for (const r of d.querySelectorAll('.pick-row.single')) {
    if (!r.querySelector('.s-on').checked) continue;
    const s = singles[Number(r.dataset.s)];
    const title = s.catalogue?.name || s.suggest?.base || s.name;
    const taken = new Set([...collections.map(c => c.name.toLowerCase()), ...make.map(m => m.name.toLowerCase())]);
    let name = cleanCollName(title) || 'Collection';
    for (let n = 2; taken.has(name.toLowerCase()); n++) name = `${cleanCollName(title).slice(0, 58)} (${n})`;
    make.push({ name, title, catalogueId: s.catalogue?.id || null, disks: [s.id] });
  }
  let made = 0;
  for (const m of make) {
    try {
      const body = { name: m.name, title: m.title || '', disks: m.disks };
      if (m.catalogueId) body.catalogueId = m.catalogueId;
      const r = await api.post('/api/collections', body, { timeout: 300000 });
      if (r.copied) toast(`${m.name}: ${r.copied === 1 ? 'one disk was' : `${r.copied} disks were`} in another collection, so copied for this one.`);
      made++;
    } catch (e) {
      toast(`${m.name}: ${e.message}`, { level: 'error' });
    }
  }
  if (made) toast(made === 1 ? `Made the collection ${make[0].name}.` : `Made ${made} collections.`);
  return made;
}

export { catalogueOn };
