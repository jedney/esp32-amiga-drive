// <ard-cycle tip="How the drive gets its address."></ard-cycle>
//   el.options = [{value, label, tip}]; el.value = 'dhcp'; listen for 'change'.
// The Amiga cycle gadget: each click shows the next choice (Shift+click or the left/up arrow
// keys: the previous one). For short lists (up to about four choices); longer ones use a select.
import { icon } from '../core/ui.js';

class ArdCycle extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    this._options = this._options || [];
    this.innerHTML = `<button type="button" data-tip-ok><span class="cycle-glyph">${icon('cycle', 'icon small')}</span><span class="cycle-value"></span></button>`;
    const b = this.querySelector('button');
    b.addEventListener('click', e => this._step(e.shiftKey ? -1 : 1));
    b.addEventListener('keydown', e => {
      const d = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }[e.key];
      if (d) { e.preventDefault(); this._step(d); }
    });
    this._render();
  }

  set options(o) { this._options = o || []; if (this._value === undefined && this._options[0]) this._value = this._options[0].value; this._render(); }
  get options() { return this._options || []; }
  set value(v) { this._value = v; this._render(); }
  get value() { return this._value; }

  _step(d) {
    const o = this.options;
    if (!o.length || this.hasAttribute('disabled')) return;
    const i = Math.max(0, o.findIndex(x => x.value === this._value));
    this._value = o[(i + d + o.length) % o.length].value;
    this._render();
    this.dispatchEvent(new Event('change', { bubbles: true }));
  }

  _render() {
    const span = this.querySelector('.cycle-value');
    if (!span) return;
    const cur = this.options.find(x => x.value === this._value);
    span.textContent = cur ? cur.label : String(this._value ?? '');
    const b = this.querySelector('button');
    const label = this.getAttribute('label') || '';
    b.setAttribute('aria-label', `${label ? label + ': ' : ''}${span.textContent}. Click for the next choice.`);
    b.toggleAttribute('disabled', this.hasAttribute('disabled'));
    // The choice's own tip, when it has one, follows the gadget's.
    const base = this._baseTip ?? (this._baseTip = this.getAttribute('tip') || '');
    if (cur?.tip) this.setAttribute('tip', `${base} ${cur.label}: ${cur.tip}`.trim());
    else if (base) this.setAttribute('tip', base);
    else this.removeAttribute('tip');
  }
}

customElements.get('ard-cycle') || customElements.define('ard-cycle', ArdCycle);
