// fold.js - the catalogue's search-key rule (docs/DESIGN.md, "Catalogue"): Unicode NFKD, drop
// combining marks, lower-case, every run of characters outside a-z0-9 becomes one space, trim.
// The drive only folds ASCII, so a query is folded here before it is sent. Checked against
// catalogue/fold-vectors.json by tools/check_web_logic.mjs.

export function fold(s) {
  return String(s ?? '').normalize('NFKD').replace(/\p{M}/gu, '').toLowerCase()
    .replace(/[^a-z0-9]+/g, ' ').trim();
}
