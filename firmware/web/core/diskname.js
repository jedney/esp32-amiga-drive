// diskname.js - what a disk image's file name says about it: the title, disk n of N and (TOSEC
// names) the year and publisher. The same rules as the drive's lib/Library DiskName.cpp; both pass
// test/test_library/disk_names.json (tools/check_web_logic.mjs).
//   parseDiskName('Lemmings (1991)(Psygnosis)(Disk 1 of 2)') -> {base: 'Lemmings', n: 1, of: 2, year: 1991, publisher: 'Psygnosis'}

const SPACE = /[ \t\n\v\f\r]/;
const isSpace = c => SPACE.test(c);
const isDigit = c => c >= '0' && c <= '9';
const isSep = c => c === ' ' || c === '_' || c === '-' || c === '.';
const lower = s => s.replace(/[A-Z]/g, c => c.toLowerCase());

function trimSpaces(s) {
  let a = 0, b = s.length;
  while (a < b && isSpace(s[a])) a++;
  while (b > a && isSpace(s[b - 1])) b--;
  return s.slice(a, b);
}

function tidy(s) {
  let o = '', space = false;
  for (const c of s) {
    if (c === '_' || isSpace(c)) { space = o.length > 0; continue; }
    if (space) o += ' ';
    space = false;
    o += c;
  }
  while (o && (o.endsWith(' ') || o.endsWith('-') || o.endsWith('_'))) o = o.slice(0, -1);
  return o;
}

// Digits at s[i] (at most 3, and not followed by a fourth): [value, next index] or null.
function number(s, i) {
  let k = i, n = 0, d = 0;
  while (k < s.length && isDigit(s[k]) && d < 3) { n = n * 10 + (s.charCodeAt(k++) - 48); d++; }
  if (!d || (k < s.length && isDigit(s[k]))) return null;
  return [n, k];
}
const skipSpaces = (s, i) => { while (i < s.length && s[i] === ' ') i++; return i; };

function yearGroup(g) {
  if (g.length < 4 || (g.slice(0, 2) !== '19' && g.slice(0, 2) !== '20')) return null;
  if (g.length > 4 && g[4] !== '-') return null;
  let digits = true;
  for (let k = 2; k < 4; k++) {
    if (isDigit(g[k])) continue;
    if (g[k] !== 'x' && g[k] !== 'X') return null;
    digits = false;
  }
  let y = digits ? Number(g.slice(0, 4)) : 0;
  if (y && (y < 1970 || y > 2100)) y = 0;
  return y;
}

function diskGroup(g) {
  let i = 0;
  const word = g.slice(0, 4) === 'disk';
  if (word) i = 4;
  i = skipSpaces(g, i);
  const a = number(g, i);
  if (!a) return null;
  i = skipSpaces(g, a[1]);
  let b = 0;
  if (g.slice(i, i + 2) === 'of') {
    i = skipSpaces(g, i + 2);
    const m = number(g, i);
    if (!m) return null;
    b = m[0];
    i = m[1];
  } else if (!word) {
    return null;
  }
  if (!word && i !== g.length) return null;
  return [a[0], b];
}

function slashGroup(g) {
  const a = number(g, 0);
  if (!a || a[1] >= g.length || g[a[1]] !== '/') return null;
  const b = number(g, a[1] + 1);
  if (!b || b[1] !== g.length) return null;
  return [a[0], b[0]];
}

function diskSuffix(t) {
  const l = lower(t);
  for (let at = l.lastIndexOf('disk'); at >= 0; at = at ? l.lastIndexOf('disk', at - 1) : -1) {
    let i = at + 4;
    while (i < l.length && isSep(l[i]) && l[i] !== '.') i++;
    const a = number(l, i);
    if (!a) continue;
    i = a[1];
    let b = 0, j = i;
    while (j < l.length && (l[j] === ' ' || l[j] === '_')) j++;
    if (l.slice(j, j + 2) === 'of') {
      j += 2;
      while (j < l.length && (l[j] === ' ' || l[j] === '_')) j++;
      const m = number(l, j);
      if (m) { b = m[0]; i = m[1]; }
    }
    if (i !== l.length) continue;
    return { cut: at, n: a[0], of: b };
  }
  return null;
}

function dSuffix(t) {
  let k = t.length;
  while (k > 0 && isDigit(t[k - 1])) k--;
  const digits = t.length - k;
  if (digits < 1 || digits > 2 || k < 3) return null;
  if (t[k - 1] !== 'd' && t[k - 1] !== 'D') return null;
  const sep = t[k - 2];
  if (sep !== '_' && sep !== ' ' && sep !== '-') return null;
  return { cut: k - 2, n: Number(t.slice(k)), of: 0 };
}

function digitSuffix(t) {
  if (t.length < 3 || !isDigit(t[t.length - 1]) || isDigit(t[t.length - 2])) return null;
  let k = t.length - 1;
  while (k > 0 && t[k - 1] === ' ') k--;
  if (k === 0 || (t[k - 1] !== '-' && t[k - 1] !== '_')) return null;
  k--;
  while (k > 0 && t[k - 1] === ' ') k--;
  if (k === 0) return null;
  return { cut: k, n: Number(t[t.length - 1]), of: 0 };
}

const firstGroup = (s, from) => {
  const a = s.indexOf('(', from), b = s.indexOf('[', from);
  return a < 0 ? b : b < 0 ? a : Math.min(a, b);
};

export function parseDiskName(stem) {
  const p = { base: '', n: 0, of: 0, year: 0, publisher: '' };
  const s = trimSpaces(String(stem ?? ''));
  const first = firstGroup(s, 0);
  let title = s.slice(0, first < 0 ? s.length : first);
  let stripped = title;
  let n = 0, of = 0, prevYear = false, havePub = false;
  for (let i = first; i >= 0 && i < s.length;) {
    const close = s[i] === '(' ? ')' : ']';
    const j = s.indexOf(close, i + 1);
    if (j < 0) { stripped += s.slice(i); break; }
    const g = trimSpaces(s.slice(i + 1, j)), lg = lower(g);
    let year = false;
    if (s[i] === '(') {
      const y = !p.year && !prevYear ? yearGroup(lg) : null;
      const dg = y === null && !n ? diskGroup(lg) : null;
      if (y !== null) { p.year = y; year = true; }
      else if (dg) { [n, of] = dg; }
      else if (prevYear && !havePub) { havePub = true; if (g !== '-') p.publisher = g; }
    } else if (!n) {
      const sg = slashGroup(lg);
      if (sg) [n, of] = sg;
    }
    prevYear = year;
    const next = firstGroup(s, j + 1);
    stripped += s.slice(j + 1, next < 0 ? s.length : next);
    i = next;
  }
  title = trimSpaces(title);
  if (!title) title = trimSpaces(stripped);
  if (!n) {
    const m = diskSuffix(title) || dSuffix(title) || digitSuffix(title);
    if (m) {
      if (tidy(title.slice(0, m.cut))) { title = title.slice(0, m.cut); n = m.n; of = m.of; }
    }
  }
  if (n < 1 || n > 24) n = of = 0;
  if (of && (of < n || of > 24)) of = 0;
  p.n = n;
  p.of = of;
  p.base = tidy(title) || tidy(s);
  return p;
}

/** The file name without its extension (.adf, .adz, .adf.gz, .zip, .dms, .ipf). */
export function stemOf(name) {
  return String(name ?? '').replace(/^.*[\\/]/, '').replace(/(\.adf\.gz|\.adf|\.adz|\.zip|\.dms|\.ipf)$/i, '');
}
