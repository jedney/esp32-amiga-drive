// <ard-button tip="Eject the disk." icon="disk" danger busy disabled why="No disk in the drive.">Eject</ard-button>
// A bevelled Amiga button (inverted bevel while pressed). While disabled or busy it ignores
// clicks but stays focusable, and its tip says why (the why attribute). type="submit" submits
// the surrounding form.
import { esc, icon } from '../core/ui.js';

class ArdButton extends HTMLElement {
  static observedAttributes = ['disabled', 'busy', 'icon'];

  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const label = this.innerHTML;
    const type = this.getAttribute('type') === 'submit' ? 'submit' : 'button';
    this.innerHTML = `<button type="${type}" data-tip-ok>${this.hasAttribute('icon') ? icon(this.getAttribute('icon'), 'icon small') : ''}${label}</button>`;
    this._sync();
    // Swallow clicks while disabled or busy, before any listener on this element sees them.
    this.addEventListener('click', e => {
      if (this.disabled || this.hasAttribute('busy')) { e.preventDefault(); e.stopImmediatePropagation(); }
    }, true);
  }

  attributeChangedCallback() { if (this._ready) this._sync(); }

  _sync() {
    const b = this.querySelector(':scope > button');
    if (!b) return;
    const off = this.disabled || this.hasAttribute('busy');
    b.setAttribute('aria-disabled', String(off));
    if (this.hasAttribute('busy')) b.setAttribute('aria-busy', 'true');
    else b.removeAttribute('aria-busy');
  }

  get disabled() { return this.hasAttribute('disabled'); }
  set disabled(v) { this.toggleAttribute('disabled', !!v); }
  get busy() { return this.hasAttribute('busy'); }
  set busy(v) { this.toggleAttribute('busy', !!v); }
  set label(text) { const b = this.querySelector(':scope > button'); if (b) b.innerHTML = esc(text); else this.textContent = text; }
  focus(o) { this.querySelector(':scope > button')?.focus(o); }
}

customElements.get('ard-button') || customElements.define('ard-button', ArdButton);
