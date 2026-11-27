// <ard-gauge tip="Space used on the SD card." value="3.2e9" max="16e9" label="3.2 GB of 16 GB" vertical></ard-gauge>
// A storage bar in the style of the Workbench "full" gauge (vertical with E and F, or across).
// Red when 90 % full or more.
import { esc } from '../core/ui.js';

class ArdGauge extends HTMLElement {
  static observedAttributes = ['value', 'max', 'label'];
  connectedCallback() { this._render(); }
  attributeChangedCallback() { if (this.isConnected) this._render(); }

  _render() {
    const v = Number(this.getAttribute('value') || 0), max = Number(this.getAttribute('max') || 0);
    const pct = max > 0 ? Math.min(1, Math.max(0, v / max)) : 0;
    const label = this.getAttribute('label') || `${Math.round(pct * 100)} % full`;
    this.toggleAttribute('full', pct >= 0.9);
    const vertical = this.hasAttribute('vertical');
    this.innerHTML = `${vertical ? '<span aria-hidden="true">F</span>' : ''}
      <div class="gauge" role="meter" aria-valuemin="0" aria-valuemax="${max}" aria-valuenow="${v}" aria-valuetext="${esc(label)}"
        style="--pct:${pct}"><div class="gauge-fill"></div></div>
      ${vertical ? '<span aria-hidden="true">E</span>' : `<span class="gauge-label">${esc(label)}</span>`}`;
  }
}

customElements.get('ard-gauge') || customElements.define('ard-gauge', ArdGauge);
