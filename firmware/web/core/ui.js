// ui.js - requesters, toasts, the busy pointer, the Guru Meditation band, copying text, and
// small formatters shared by every page.
import { iconHref } from './theme.js';

/** Escapes text for use inside HTML markup (template strings). */
export function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);
}

/** An icon from the theme's icon sheet (img/icons*.svg, made by tools/make_icons.py). */
export function icon(id, cls = 'icon') {
  return `<svg class="${cls}" aria-hidden="true" focusable="false"><use href="${esc(iconHref(id))}"></use></svg>`;
}

/**
 * An Amiga requester (a modal <dialog>): the positive action on the left, Cancel on the right.
 * Resolves true for the positive action, false for Cancel or Escape. Danger requesters must say
 * exactly what will happen: "Delete 3 disks? They go to the Trashcan and can be restored."
 *   requester({title, text | html, ok, okTip, cancel, cancelTip, danger, confirmText})   cancel: null = OK only
 * confirmText: the positive action stays off until this exact text is typed (e.g. "FORMAT").
 */
export function requester({ title = 'Retro Amiga Drive', text = '', html = '', ok = 'OK', okTip = 'Go ahead.',
                            cancel = 'Cancel', cancelTip = 'Close this and change nothing.', danger = false,
                            confirmText = '' } = {}) {
  return new Promise(resolve => {
    const d = document.createElement('dialog');
    d.className = 'requester';
    d.setAttribute('aria-labelledby', 'req-title');
    d.innerHTML = `
      <div class="req-title" id="req-title">${esc(title)}</div>
      <div class="req-body">${html || `<p>${esc(text)}</p>`}
        ${confirmText ? `<p class="req-confirm"><label>Type <strong>${esc(confirmText)}</strong> to confirm:
          <input type="text" autocomplete="off" spellcheck="false" data-tip="Type ${esc(confirmText)} here, exactly as shown, to go ahead."></label></p>` : ''}</div>
      <div class="req-buttons">
        <ard-button class="req-ok" tip="${esc(okTip)}" ${danger ? 'danger' : ''} ${confirmText ? `disabled why="Type ${esc(confirmText)} first."` : ''}>${esc(ok)}</ard-button>
        ${cancel === null ? '' : `<ard-button class="req-cancel" tip="${esc(cancelTip)}">${esc(cancel)}</ard-button>`}
      </div>`;
    const shell = document.getElementById('shell');
    let result = false;
    const okBtn = d.querySelector('.req-ok');
    const typed = d.querySelector('.req-confirm input');
    typed?.addEventListener('input', () => { okBtn.disabled = typed.value !== confirmText; });
    typed?.addEventListener('keydown', e => { if (e.key === 'Enter' && typed.value === confirmText) { e.preventDefault(); result = true; d.close(); } });
    okBtn.addEventListener('click', () => { result = true; d.close(); });
    d.querySelector('.req-cancel')?.addEventListener('click', () => d.close());
    d.addEventListener('close', () => {
      if (shell && !document.querySelector('dialog[open]')) shell.inert = false;
      setTimeout(() => d.remove(), 200);
      resolve(result);
    });
    document.body.append(d);
    if (shell) shell.inert = true;
    d.showModal();
    // A danger requester starts on Cancel (or the confirm field), so Enter alone can't do the damage.
    (typed || d.querySelector(danger && cancel !== null ? '.req-cancel button' : '.req-ok button'))?.focus();
  });
}

/** A toast at the bottom right. Errors, and toasts with an action ({label, tip, run}), stay until closed; others go after 5 s. */
export function toast(text, { level = 'info', timeout, action = null } = {}) {
  const stack = document.querySelector('ard-toast-stack');
  if (stack) return stack.add(text, level, timeout ?? (level === 'error' || action ? 0 : 5000), action);
  else console.log(`[${level}] ${text}`);
}

let busyCount = 0;
/** Shows the Workbench busy pointer while `work` (a promise or function) runs. Returns its result. */
export async function busy(work) {
  busyCount++;
  document.documentElement.classList.add('busy');
  try {
    return await (typeof work === 'function' ? work() : work);
  } finally {
    if (--busyCount === 0) document.documentElement.classList.remove('busy');
  }
}

/** Shows or hides the Guru Meditation band (lost contact with the drive). */
export function guru(on) {
  const g = document.getElementById('guru');
  if (g) g.hidden = !on;
}

/**
 * Copies text without the Clipboard API (the page is plain HTTP on a LAN, not a secure
 * context). Falls back to a requester with the text selected and a "Press Ctrl+C" hint.
 */
export async function copyText(text) {
  const ta = document.createElement('textarea');  // tip-ok: off screen, never seen
  ta.value = text;
  ta.setAttribute('readonly', '');
  ta.setAttribute('data-tip-ok', '');
  ta.style.cssText = 'position:fixed;left:-9999px;top:0;opacity:0';
  document.body.append(ta);
  ta.select();
  let ok = false;
  try { ok = document.execCommand('copy'); } catch { ok = false; }
  ta.remove();
  if (ok) { toast('Copied.'); return true; }
  const mac = /Mac|iPhone|iPad/.test(navigator.platform || navigator.userAgent);
  const p = requester({
    title: 'Copy', ok: 'Done', okTip: 'Close this once you have copied the text.', cancel: null,
    html: `<p>Press ${mac ? '⌘C' : 'Ctrl+C'} to copy the selected text, then click Done.</p>
           <textarea readonly data-tip-ok>${esc(text)}</textarea>`,
  });
  requestAnimationFrame(() => document.querySelector('dialog.requester textarea')?.select());
  await p;
  return false;
}

/** 901120 -> "880 KB", 1536 -> "1.5 KB" (1024-based, as AmigaDOS). */
export function formatBytes(n) {
  if (n == null || isNaN(n)) return '';
  const u = ['bytes', 'KB', 'MB', 'GB', 'TB'];
  let i = 0;
  while (Math.abs(n) >= 1024 && i < u.length - 1) { n /= 1024; i++; }
  return i === 0 ? `${n} ${n === 1 ? 'byte' : 'bytes'}` : `${n >= 100 || n % 1 === 0 ? Math.round(n) : n.toFixed(1)} ${u[i]}`;
}

/** Seconds -> "3 d 4 h", "2 h 5 min", "4 min 10 s", "12 s". */
export function formatDuration(s) {
  s = Math.max(0, Math.floor(s || 0));
  const d = Math.floor(s / 86400), h = Math.floor(s % 86400 / 3600), m = Math.floor(s % 3600 / 60), r = s % 60;
  if (d) return `${d} d ${h} h`;
  if (h) return `${h} h ${m} min`;
  if (m) return `${m} min ${r} s`;
  return `${r} s`;
}

/** A Date, ISO string or ms -> "just now", "5 min ago", "3 h ago", "2 days ago", or the date. */
export function timeAgo(t) {
  const ms = t instanceof Date ? t.getTime() : typeof t === 'string' ? Date.parse(t) : t;
  if (!ms || isNaN(ms)) return '';
  const s = (Date.now() - ms) / 1000;
  if (s < 45) return 'just now';
  if (s < 3600) return `${Math.round(s / 60)} min ago`;
  if (s < 86400) return `${Math.round(s / 3600)} h ago`;
  if (s < 30 * 86400) { const d = Math.round(s / 86400); return `${d} ${d === 1 ? 'day' : 'days'} ago`; }
  return new Date(ms).toLocaleDateString();
}

/** Calls fn at most once per `ms`, with the last arguments (trailing edge). */
export function debounce(fn, ms) {
  let t;
  const d = (...a) => { clearTimeout(t); t = setTimeout(() => fn(...a), ms); };
  d.cancel = () => clearTimeout(t);
  return d;
}
