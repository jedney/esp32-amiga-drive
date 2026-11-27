// <ard-empty icon="drawer" text="No disks yet." hint="Drag disk images onto this window to add them."
//            action="Add disks" action-tip="Choose disk images on this computer to add."></ard-empty>
// A friendly empty state: what's missing, how to fix it, and (optionally) the button that does.
// Fires 'action' when the button is clicked.
import { esc, icon } from '../core/ui.js';

class ArdEmpty extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const a = n => this.getAttribute(n) || '';
    this.innerHTML = `${a('icon') ? icon(a('icon')) : ''}<p>${esc(a('text'))}</p>
      ${a('hint') ? `<p class="hint">${esc(a('hint'))}</p>` : ''}
      ${a('action') ? `<ard-button tip="${esc(a('action-tip') || a('hint'))}">${esc(a('action'))}</ard-button>` : ''}`;
    this.querySelector('ard-button')?.addEventListener('click', () => this.dispatchEvent(new CustomEvent('action', { bubbles: true })));
  }
}

customElements.get('ard-empty') || customElements.define('ard-empty', ArdEmpty);
