// catalogue.js - the software catalogue from the page's side (docs/web-api.md §10): CRC lookups
// (cached), title search with the folded query, full entries (cached), and the artwork to show.
// Everything returns empty when the drive has no catalogue (capability "catalogue").
import { get } from './api.js';
import { hasCapability } from './registry.js';
import { fold } from './fold.js';

export const catalogueOn = () => hasCapability('catalogue');

const lookups = new Map(), entries = new Map();

/** Every title holding a disk with this CRC32 (8 hex digits): [{id, name, disk, of}]. */
export async function lookup(crc) {
  if (!catalogueOn() || !/^[0-9a-f]{8}$/i.test(crc || '')) return [];
  if (!lookups.has(crc)) lookups.set(crc, get(`/api/catalogue/lookup?crc=${crc}`).catch(e => { lookups.delete(crc); throw e; }));
  return lookups.get(crc);
}

/** Titles matching the text, best first: [{id, name, year, publisher, type, disks}]. */
export async function search(text, limit = 10) {
  const q = fold(text);
  if (!catalogueOn() || q.length < 2) return [];
  return get(`/api/catalogue/search?q=${encodeURIComponent(q)}&limit=${limit}`);
}

/** The full record: {id, name, year, publisher, type, url, disks: [{crc, disk, of}], images: [...]}. */
export async function entry(id) {
  if (!catalogueOn() || !id) return null;
  if (!entries.has(id)) entries.set(id, get(`/api/catalogue/entry/${encodeURIComponent(id)}`).catch(e => { entries.delete(id); throw e; }));
  return entries.get(id);
}

const REGIONS = ['EU', 'UK', 'WW'];
const rank = i => { const r = REGIONS.indexOf(i.region); return r < 0 ? REGIONS.length : r; };

/** The image to show for a title: a logo, else fanart, else a box front, in the region order
 *  Europe, UK, World, then any. "" for none. (On the setup network there is no internet: the
 *  page hides an image that doesn't load.) */
export function artwork(e) {
  const imgs = e?.images || [];
  for (const kind of [/logo/i, /fanart/i, /box/i]) {
    const pick = imgs.filter(i => kind.test(i.kind || '')).sort((a, b) => rank(a) - rank(b))[0];
    if (pick) return pick.url;
  }
  return '';
}

/** "Deluxe Paint V v5.2 (Application, 1995, Electronic Arts)". */
export function describe(t) {
  if (!t) return '';
  const extra = [t.type, t.year, t.publisher].filter(Boolean).join(', ');
  return extra ? `${t.name} (${extra})` : t.name;
}

/** "disk 2 of 4", "disk 2", "". */
export function diskOf(disk, of) {
  if (!disk) return '';
  return of ? `disk ${disk} of ${of}` : `disk ${disk}`;
}
