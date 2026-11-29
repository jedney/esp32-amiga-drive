// labelart.js - label pictures in the browser: the label's geometry (the brief: 63.5 × 72 mm,
// folds at 74.9 % and 79.6 %), the overlay guides, URLs of a collection's label and thumbnail,
// thumbnails drawn on a canvas (the drive can't encode pictures), the crop to 1500 × 1700, and the
// Avery L7164 sheet. docs/DESIGN.md "Labels".
import { ApiError, noteContact } from './api.js';
import { esc } from './ui.js';

/** The label in the brief's 750 × 850 px reference grid (300 dpi). */
export const LABEL = { wMm: 63.5, hMm: 72, w: 750, h: 850, fold1: 637, fold2: 677, flat1: 647, flat2: 667 };
export const ASPECT = LABEL.wMm / LABEL.hMm;
/** What the crop tool makes (600 dpi) and the thumbnail size. */
export const OUT = { w: 1500, h: 1700 };
export const THUMB = { w: 188, h: 213 };
/** Avery L7164 on A4 portrait (mm): 3 × 4 labels, from Avery's Word template (css/print.css draws it). */
export const SHEET = { w: 210, h: 297, cols: 3, rows: 4, left: 7.21, top: 4.6, pitchX: 66.04, pitchY: 71.97, radius: 3 };

const q = s => encodeURIComponent(s);
/** The label's (or its thumbnail's) URL; the ETag in the query lets the browser keep it. */
export const labelUrl = (id, etag = '', { thumb = false } = {}) =>
  `/api/labels/${q(id)}?${thumb ? 'thumb=1&' : ''}v=${q(etag || Date.now())}`;
export const candidateUrl = (id, v = Date.now()) => `/api/labels/${q(id)}?candidate=1&v=${q(v)}`;

/**
 * The guides over a label picture: an SVG in the 750 × 850 grid, stretched over its frame.
 * show: {folds, spine, safe, corners}.
 */
export function overlaySvg(show) {
  const L = LABEL, p = [];
  if (show.safe) {
    p.push(`<rect class="g-safe" x="24" y="24" width="702" height="${L.fold1 - 12 - 24}"/>`);
    p.push(`<rect class="g-safe" x="24" y="${L.fold2 + 12}" width="702" height="${L.h - 24 - L.fold2 - 12}"/>`);
  }
  if (show.spine) p.push(`<rect class="g-spine" x="0" y="${L.flat1}" width="${L.w}" height="${L.flat2 - L.flat1}"/>`);
  if (show.folds) for (const y of [L.fold1, L.fold2]) p.push(`<line class="g-fold" x1="0" y1="${y}" x2="${L.w}" y2="${y}"/>`);
  if (show.corners) {
    // The die-cut corners are rounded (about 3 mm): keep them free of detail.
    const r = Math.round(3 / L.wMm * L.w);
    p.push(`<path class="g-corner" d="M0 ${r} A${r} ${r} 0 0 1 ${r} 0 M${L.w - r} 0 A${r} ${r} 0 0 1 ${L.w} ${r}
      M${L.w} ${L.h - r} A${r} ${r} 0 0 1 ${L.w - r} ${L.h} M${r} ${L.h} A${r} ${r} 0 0 1 0 ${L.h - r}"/>`);
  }
  return `<svg class="lbl-guides" viewBox="0 0 ${L.w} ${L.h}" preserveAspectRatio="none" aria-hidden="true">${p.join('')}</svg>`;
}

/** The overlay toggles' markup (each a native checkbox with its tip). */
export function guideToggles(show) {
  const items = [
    ['folds', 'Fold lines', 'Show where the label folds over the disk\'s bottom edge (74.9 % and 79.6 % down).'],
    ['spine', 'Spine band', 'Show the flat middle of the spine, where its one line of text goes.'],
    ['safe', 'Safe areas', 'Show where text and faces are safe: 2 mm in from the edges and 1 mm clear of the folds.'],
    ['corners', 'Corners', 'Show the label\'s rounded corners: keep them free of detail.'],
  ];
  return `<div class="lbl-toggles" role="group" aria-label="Guides">${items.map(([k, label, tip]) =>
    `<label class="lbl-tog"><input type="checkbox" data-guide="${k}" ${show[k] ? 'checked' : ''} data-tip="${esc(tip)}"> ${esc(label)}</label>`).join('')}</div>`;
}

/** Loads an image (URL or Blob) into an <img>, resolving once it has decoded. */
export function loadImage(src) {
  return new Promise((resolve, reject) => {
    const img = new Image();
    let url = '';
    if (src instanceof Blob) url = src = URL.createObjectURL(src);
    img.onload = () => { if (url) URL.revokeObjectURL(url); resolve(img); };
    img.onerror = () => { if (url) URL.revokeObjectURL(url); reject(new Error("That picture couldn't be opened.")); };
    img.src = src;
  });
}

function canvasBlob(canvas, type, quality) {
  return new Promise((resolve, reject) => canvas.toBlob(b => (b ? resolve(b) : reject(new Error("The picture couldn't be made."))), type, quality));
}

/** The picture squeezed into w × h (the label's whole area: the print stretches it the same way). */
export async function drawTo(img, w, h, quality) {
  const c = document.createElement('canvas');  // tip-ok: never in the page
  c.width = w;
  c.height = h;
  const g = c.getContext('2d');
  g.imageSmoothingQuality = 'high';
  g.drawImage(img, 0, 0, w, h);
  return canvasBlob(c, 'image/jpeg', quality);
}
export const makeThumb = img => drawTo(img, THUMB.w, THUMB.h, 0.85);

/**
 * The crop: the part of the image under the 63.5:72 frame, at 1500 × 1700. view: {scale (image
 * px per frame px... as rendered), x, y (the image's top-left in frame coordinates)}, frameW: the
 * frame's width in CSS px.
 */
export async function renderCrop(img, view, frameW) {
  const c = document.createElement('canvas');  // tip-ok: never in the page
  c.width = OUT.w;
  c.height = OUT.h;
  const g = c.getContext('2d');
  g.fillStyle = '#FFFFFF';  // bare paper where the picture doesn't reach (not a theme colour: print output)
  g.fillRect(0, 0, OUT.w, OUT.h);
  const k = OUT.w / frameW;
  g.imageSmoothingQuality = 'high';
  g.drawImage(img, view.x * k, view.y * k, img.naturalWidth * view.scale * k, img.naturalHeight * view.scale * k);
  return canvasBlob(c, 'image/jpeg', 0.92);
}

/** PUTs a picture as the label (or ?thumb=1 its thumbnail). Resolves with the reply. */
export async function putPicture(id, blob, { thumb = false, onProgress } = {}) {
  const { upload } = await import('./api.js');
  return upload(`/api/labels/${q(id)}${thumb ? '?thumb=1' : ''}`, blob, { method: 'PUT', contentType: blob.type || 'image/jpeg', onProgress });
}

const thumbing = new Set();
/**
 * A label without a thumbnail (a picture copied in on a PC, or just accepted): drawn from the
 * label and saved. Resolves true when one was made.
 */
export async function ensureThumb(id, etag) {
  if (thumbing.has(id)) return false;
  thumbing.add(id);
  try {
    const r = await fetch(labelUrl(id, etag));
    noteContact();
    if (!r.ok) throw new ApiError(r.status, 'http', "The label couldn't be loaded.");
    const img = await loadImage(await r.blob());
    await putPicture(id, await makeThumb(img), { thumb: true });
    return true;
  } catch {
    return false;
  } finally {
    thumbing.delete(id);
  }
}

/** A label thumbnail <img> for lists; wireThumbs() makes the missing ones. */
export const thumbImg = (id, etag, alt = '') =>
  `<img alt="${esc(alt)}" loading="lazy" decoding="async" data-label-id="${esc(id)}" data-etag="${esc(etag)}" src="${esc(labelUrl(id, etag, { thumb: true }))}">`;
export function wireThumbs(root) {
  for (const img of root.querySelectorAll('img[data-label-id]')) {
    img.addEventListener('error', async () => {
      const { labelId: id, etag } = img.dataset;
      if (await ensureThumb(id, etag)) img.src = labelUrl(id, `${etag}-${Date.now()}`, { thumb: true });
      else img.hidden = true;
    }, { once: true });
  }
}

/** Saves a text as a file (the copy-the-prompt download). */
export function downloadText(name, text) {
  const a = document.createElement('a');  // tip-ok: clicked at once, never shown
  a.href = URL.createObjectURL(new Blob([text], { type: 'text/plain;charset=utf-8' }));
  a.download = name;
  document.body.append(a);
  a.click();
  setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 1000);
}
