// <ard-toggle tip="Silence every drive sound." label="Mute" checked></ard-toggle>
// The Amiga check gadget (a real checkbox underneath). el.checked; 'change' bubbles.
import { esc, icon } from '../core/ui.js';

class ArdToggle extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const label = this.getAttribute('label') || '';
    this.innerHTML = `<label><input type="checkbox" data-tip-ok ${this.hasAttribute('checked') ? 'checked' : ''}
      ${label ? '' : `aria-label="${esc(this.getAttribute('aria-label') || 'On')}"`}><span class="check">${icon('check', 'icon small')}</span>${label ? `<span>${esc(label)}</span>` : ''}</label>`;
    if (this._pending !== undefined) this.checked = this._pending;
  }
  get input() { return this.querySelector('input'); }
  get checked() { return this.input ? this.input.checked : !!this._pending; }
  set checked(v) { if (this.input) this.input.checked = !!v; else this._pending = !!v; }
  get disabled() { return !!this.input?.disabled; }
  set disabled(v) { if (this.input) this.input.disabled = !!v; }
  focus(o) { this.input?.focus(o); }
}

customElements.get('ard-toggle') || customElements.define('ard-toggle', ArdToggle);
