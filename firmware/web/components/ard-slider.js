// <ard-slider tip="How loud the drive sounds are." min="0" max="100" step="1" unit="%" value="60"></ard-slider>
// An Amiga proportional gadget (a styled range input) with a number field and its unit; both
// stay in step. 'input' while dragging or typing, 'change' when a value is committed.
import { esc } from '../core/ui.js';

class ArdSlider extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const a = n => esc(this.getAttribute(n) ?? '');
    const label = this.getAttribute('label') || 'Value';
    this.innerHTML = `<input type="range" data-tip-ok min="${a('min')}" max="${a('max')}" step="${a('step') || 1}" aria-label="${esc(label)}">
      <span class="slider-num"><input type="number" data-tip-ok min="${a('min')}" max="${a('max')}" step="${a('step') || 1}" inputmode="numeric" aria-label="${esc(label)}${this.getAttribute('unit') ? ' in ' + a('unit') : ''}">${this.getAttribute('unit') ? `<span class="unit">${a('unit')}</span>` : ''}</span>`;
    const [range, num] = this.querySelectorAll('input');
    this._range = range;
    this._num = num;
    this.value = this._pending ?? this.getAttribute('value') ?? range.min;
    range.addEventListener('input', e => { e.stopPropagation(); num.value = range.value; this.dispatchEvent(new Event('input', { bubbles: true })); });
    range.addEventListener('change', e => { e.stopPropagation(); this.dispatchEvent(new Event('change', { bubbles: true })); });
    num.addEventListener('input', e => {
      e.stopPropagation();
      if (num.value !== '' && num.checkValidity()) { range.value = num.value; this.dispatchEvent(new Event('input', { bubbles: true })); }
    });
    num.addEventListener('change', e => {
      e.stopPropagation();
      const v = this._clamp(num.value);
      num.value = range.value = v;
      this.dispatchEvent(new Event('change', { bubbles: true }));
    });
  }

  _clamp(v) {
    const min = Number(this.getAttribute('min') ?? -Infinity), max = Number(this.getAttribute('max') ?? Infinity);
    const step = Number(this.getAttribute('step') || 1);
    let n = Number(v);
    if (isNaN(n)) n = Number(this._range.value);
    n = Math.min(max, Math.max(min, n));
    return Math.round((n - (isFinite(min) ? min : 0)) / step) * step + (isFinite(min) ? min : 0);
  }

  get value() { return this._range ? Number(this._num.value || this._range.value) : Number(this._pending); }
  set value(v) {
    if (!this._range) { this._pending = v; return; }
    this._range.value = v;
    this._num.value = v;
  }
  get disabled() { return !!this._range?.disabled; }
  set disabled(v) { if (this._range) this._range.disabled = this._num.disabled = !!v; }
}

customElements.get('ard-slider') || customElements.define('ard-slider', ArdSlider);
