// theme.js - the look of the page, chosen per browser (Settings > Appearance, localStorage):
// colours, font, window gadgets, desktop, icons, favicon and busy pointer. index.html applies the
// saved theme before anything is drawn; apply() switches it live. CSS: tokens.css, themes.css.

export const THEMES = [
  { value: 'wb13', label: 'Workbench 1.3', tip: 'Blue and orange, as the Amiga 500.' },
  { value: 'wb20', label: 'Workbench 2.0', tip: 'Grey and blue, as the Amiga 3000 and 1200.' },
  { value: 'os4', label: 'AmigaOS 4.1', tip: 'Smooth colour icons, soft gadgets and a modern font.' },
  { value: 'contrast', label: 'High contrast', tip: 'White and yellow on black, easiest to read.' },
];

// The icon sheet, favicon and busy pointer of each theme (tools/make_icons.py makes them); the
// others use the Workbench 1.3 ones.
const OWN_ART = new Set(['wb20', 'os4']);
const known = t => THEMES.some(x => x.value === t);

/** The theme on screen. A saved 'wb31' (before Workbench 2.0 replaced it) is Workbench 2.0. */
export function current() {
  const t = document.documentElement.dataset.theme;
  return t === 'wb31' ? 'wb20' : known(t) ? t : 'wb13';
}

const suffix = t => OWN_ART.has(t) ? `-${t}` : '';
/** The icon sheet of a theme (default: the one on screen). */
export const sheet = (t = current()) => `/img/icons${suffix(t)}.svg`;
/** An icon's reference, for <use href>. */
export const iconHref = (id, t = current()) => `${sheet(t)}#${id}`;

/** Switches the theme now, and keeps it for this browser. */
export function apply(t) {
  if (!known(t)) t = 'wb13';
  const root = document.documentElement;
  root.dataset.theme = t;
  try { localStorage.setItem('ard.theme', t); } catch { /* private mode: until the page is closed */ }
  const fav = document.querySelector('link[rel="icon"]');
  if (fav) fav.href = `/img/favicon${suffix(t)}.svg`;
  const to = sheet(t);
  for (const u of document.querySelectorAll('use[href^="/img/icons"]')) {
    u.setAttribute('href', u.getAttribute('href').replace(/^\/img\/icons[^#]*\.svg/, to));
  }
  dispatchEvent(new CustomEvent('ard-theme', { detail: t }));
}
