// registry.js - the pages: the firmware's menu manifest (GET /api/ui), merged with pages the
// front end registers itself, and their modules, imported the first time they're shown.
import { get } from './api.js';
import { store } from './store.js';

const local = new Map();      // id -> page entry registered in JS
let every = [];               // every page, sorted by order
let pages = [];               // the menu at the current UI level
let capabilities = {};
let uiLevel = 'clean';

// The UI levels (setting ui.level, on the drive): each shows what the ones before it show, and more.
export const LEVELS = ['clean', 'setup', 'advanced'];
const rank = l => Math.max(0, LEVELS.indexOf(l || 'clean'));
const modules = new Map();    // id -> Promise(page instance)

/**
 * Registers a page from the front end: {id, title, tip, icon, module, order}. The firmware's
 * manifest wins for the same id. Most pages come from the firmware (webui::addPage), so a
 * page appears only when its feature exists.
 */
export function registerPage(p) {
  if (!p.id || !p.title || !p.tip || !p.module) throw new Error(`registerPage: ${p.id}: id, title, tip and module are required`);
  local.set(p.id, p);
  rebuild(store.get('_ui'));
}

function rebuild(manifest) {
  const byId = new Map(local);
  for (const p of manifest?.pages || []) byId.set(p.id, { ...local.get(p.id), ...p });
  every = [...byId.values()].sort((a, b) => (a.order ?? 50) - (b.order ?? 50));
  uiLevel = LEVELS.includes(manifest?.level) ? manifest.level : 'clean';
  pages = every.filter(p => rank(p.level) <= rank(uiLevel));
  capabilities = manifest?.capabilities || {};
}

/** Fetches /api/ui and rebuilds the menu. Throws if the drive can't be reached. */
export async function loadManifest() {
  const m = await get('/api/ui');
  rebuild(m);
  store.set('_ui', m);
  return m;
}

export const allPages = () => pages;
export const page = id => pages.find(p => p.id === id);
/** A page that exists but isn't shown at the current UI level (or undefined). */
export const hiddenPage = id => page(id) ? undefined : every.find(p => p.id === id);
/** The UI level: 'clean', 'setup' or 'advanced'. */
export const level = () => uiLevel;
/** True when the UI level is at least `l`. */
export const atLeast = l => rank(uiLevel) >= rank(l);
export const hasCapability = name => !!capabilities[name];
/** The page "/" opens: DF0 when there is one, else the first in the menu. */
export const defaultPage = () => page('drive') || pages[0];

/** The page's instance (its module's default export, a Page subclass), loaded once. */
export function instance(id) {
  const p = page(id);
  if (!p) return Promise.reject(new Error(`No page ${id}`));
  if (!modules.has(id)) {
    const url = '/' + p.module.replace(/^\/+/, '');
    modules.set(id, import(url).then(mod => {
      const Cls = mod.default;
      const inst = new Cls();
      inst.id = id;
      if (!inst.title) inst.title = p.title;
      return inst;
    }).catch(e => { modules.delete(id); throw e; }));
  }
  return modules.get(id);
}
