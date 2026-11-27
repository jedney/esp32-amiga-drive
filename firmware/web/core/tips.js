// tips.js - the one shared tooltip. Any element with tip="..." (custom elements) or
// data-tip="..." (native ones) gets it:
//  - after 400 ms of mouse hover, or at once on keyboard focus; hidden on leave, blur, Escape
//  - on touch, after a 500 ms long press (the tap that follows is swallowed)
//  - in help mode (the "?" in the screen bar), a tap or click shows the tip instead of acting
// A disabled control shows its why="..." instead, so it explains why it can't be used.
// Positioned with CSS anchor positioning where supported, else by script; shown as a popover
// (top layer, so it sits above requesters) where supported.
import { signal } from './store.js';

export const helpMode = signal(false);

const SEL = '[data-tip], [tip]';
const canAnchor = typeof CSS !== 'undefined' && CSS.supports('anchor-name: --a') && CSS.supports('position-area: block-end');
let tip, current = null, hoverTimer = 0, pressTimer = 0, swallowClick = false, pressStart = null;

function textFor(el) {
  const disabled = el.hasAttribute('disabled') || el.getAttribute('aria-disabled') === 'true' ||
    el.querySelector?.(':scope > button[aria-disabled="true"]');
  return (disabled && el.getAttribute('why')) || el.getAttribute('tip') || el.dataset.tip || '';
}

const focusTarget = el => (el.matches('button, input, select, textarea, a[href], [tabindex]') ? el
  : el.querySelector('button, input, select, textarea, a[href]') || el);

function place(el) {
  if (canAnchor) return;
  const r = el.getBoundingClientRect();
  const t = tip.getBoundingClientRect();
  let top = r.bottom + 6;
  if (top + t.height > innerHeight - 4 && r.top - t.height - 6 > 4) top = r.top - t.height - 6;
  let left = r.left + r.width / 2 - t.width / 2;
  left = Math.max(8, Math.min(left, innerWidth - t.width - 8));
  tip.style.top = `${Math.round(top)}px`;
  tip.style.left = `${Math.round(left)}px`;
}

export function show(el) {
  const text = textFor(el);
  if (!text) return;
  hide();
  current = el;
  tip.textContent = text;
  if (canAnchor) {
    el.style.setProperty('anchor-name', '--tip-anchor');
    tip.classList.add('anchored');
  }
  if (tip.showPopover) {
    try { tip.showPopover(); } catch { /* already open */ }
  } else {
    tip.hidden = false;
  }
  place(el);
  focusTarget(el).setAttribute('aria-describedby', 'tip');
}

export function hide() {
  clearTimeout(hoverTimer);
  if (!current) return;
  current.style.removeProperty('anchor-name');
  focusTarget(current).removeAttribute('aria-describedby');
  current = null;
  if (tip.hidePopover) {
    try { tip.hidePopover(); } catch { /* already closed */ }
  } else {
    tip.hidden = true;
  }
}

function setHelp(on) {
  document.documentElement.dataset.help = on ? 'on' : 'off';
  const b = document.getElementById('help-toggle');
  if (b) b.setAttribute('aria-pressed', String(on));
  if (!on) hide();
}

export function init() {
  tip = document.getElementById('tip');
  if (!tip.showPopover) { tip.removeAttribute('popover'); tip.hidden = true; }
  helpMode.subscribe(setHelp);
  setHelp(false);

  document.addEventListener('pointerover', e => {
    if (e.pointerType === 'touch' || helpMode.value) return;
    const el = e.target.closest?.(SEL);
    if (!el || el === current) return;
    clearTimeout(hoverTimer);
    hoverTimer = setTimeout(() => show(el), 400);
  });
  document.addEventListener('pointerout', e => {
    if (e.pointerType === 'touch' || helpMode.value) return;
    const el = e.target.closest?.(SEL);
    if (!el || (e.relatedTarget && el.contains(e.relatedTarget))) return;
    clearTimeout(hoverTimer);
    if (el === current) hide();
  });
  document.addEventListener('focusin', e => {
    if (helpMode.value) return;
    const el = e.target.closest?.(SEL);
    // Keyboard focus only: a mouse click focuses too, and hover already covers that.
    if (el && e.target.matches(':focus-visible')) show(el);
  });
  document.addEventListener('focusout', e => {
    if (current && current.contains(e.target) && !current.contains(e.relatedTarget)) hide();
  });
  document.addEventListener('keydown', e => { if (e.key === 'Escape' && current) hide(); });
  addEventListener('scroll', () => { if (current && !helpMode.value) hide(); }, { passive: true, capture: true });

  // Touch: a long press shows the tip.
  document.addEventListener('pointerdown', e => {
    if (e.pointerType !== 'touch') { if (!helpMode.value && current && !current.contains(e.target)) hide(); return; }
    const el = e.target.closest?.(SEL);
    if (current && current !== el) hide();
    if (!el || helpMode.value) return;
    pressStart = { x: e.clientX, y: e.clientY };
    clearTimeout(pressTimer);
    pressTimer = setTimeout(() => { swallowClick = true; show(el); }, 500);
  });
  document.addEventListener('pointermove', e => {
    if (pressStart && Math.hypot(e.clientX - pressStart.x, e.clientY - pressStart.y) > 10) { clearTimeout(pressTimer); pressStart = null; }
  });
  const endPress = () => { clearTimeout(pressTimer); pressStart = null; };
  document.addEventListener('pointerup', endPress);
  document.addEventListener('pointercancel', endPress);
  document.addEventListener('contextmenu', e => { if (swallowClick) e.preventDefault(); });

  // Help mode, and the click after a long press: show the tip instead of acting.
  const intercept = e => {
    if (e.target.closest?.('#help-toggle')) return;
    if (swallowClick && e.type === 'click') { swallowClick = false; e.preventDefault(); e.stopPropagation(); return; }
    if (!helpMode.value) return;
    const el = e.target.closest?.(SEL);
    if (!el) { if (e.type === 'click') hide(); return; }
    e.preventDefault();
    e.stopPropagation();
    if (e.type === 'click') show(el);
  };
  document.addEventListener('click', intercept, true);
  document.addEventListener('mousedown', e => { if (helpMode.value && e.target.closest?.(SEL) && !e.target.closest('#help-toggle')) e.preventDefault(); }, true);
  document.addEventListener('change', e => { if (helpMode.value) e.stopPropagation(); }, true);
}
