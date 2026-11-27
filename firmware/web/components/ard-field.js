// <ard-field label="Eject gap" tip="How long the drive stays empty between disks."> <input data-tip-ok ...> </ard-field>
// A labelled form row: the label, the control(s), a status line (badges, "Saved ✓") and an inline
// error under the control. The tip covers the whole row, so the controls inside it carry
// data-tip-ok.
import { esc } from '../core/ui.js';

let nextId = 1;

class ArdField extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const kids = [...this.childNodes];
    const id = `fld${nextId++}`;
    this.innerHTML = `<div class="field">
        <label class="field-label" id="${id}-l">${esc(this.getAttribute('label') || '')}</label>
        <div class="field-control"></div>
        <div class="field-status"></div>
        <p class="field-error" id="${id}-e" role="alert" hidden></p>
      </div>`;
    const ctl = this.querySelector('.field-control');
    ctl.append(...kids);
    const first = ctl.querySelector('input:not([type="hidden"]), select, textarea');
    if (first) {
      if (!first.id) first.id = `${id}-c`;
      this.querySelector('label').htmlFor = first.id;
      first.setAttribute('aria-errormessage', `${id}-e`);
    } else {
      ctl.setAttribute('role', 'group');
      ctl.setAttribute('aria-labelledby', `${id}-l`);
    }
  }

  get control() { return this.querySelector('.field-control'); }
  get status() { return this.querySelector('.field-status'); }

  /** Shows a plain-language error under the control; '' clears it. */
  setError(msg) {
    const e = this.querySelector('.field-error');
    e.textContent = msg || '';
    e.hidden = !msg;
    this.classList.toggle('invalid', !!msg);
    for (const c of this.control.querySelectorAll('input, select, textarea')) {
      c.setAttribute('aria-invalid', String(!!msg));
    }
  }

  /** Shows "Saved ✓" for a moment. */
  flashSaved(text = 'Saved ✓') {
    let s = this.status.querySelector('.saved');
    if (!s) { s = document.createElement('span'); s.className = 'saved'; s.setAttribute('role', 'status'); this.status.prepend(s); }
    s.textContent = text;
    clearTimeout(this._t);
    this._t = setTimeout(() => s.remove(), 2000);
  }
}

customElements.get('ard-field') || customElements.define('ard-field', ArdField);
