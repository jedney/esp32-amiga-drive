// <ard-led></ard-led>
// A floppy disk lit like the drive's LED (state drive.led): blue = disk in, green = reading,
// red = writing, off = no disk. The LED's "saving" state (writes not yet saved to flash) shows as
// a disk in (or none, if it was ejected): the screen bar's crossed-out power icon says that.
import { store } from '../core/store.js';
import { icon } from '../core/ui.js';

const WORDS = { off: 'No disk', blue: 'Disk in', green: 'Reading', red: 'Writing' };

class ArdLed extends HTMLElement {
  connectedCallback() {
    if (!this._ready) {
      this._ready = true;
      this.innerHTML = icon('floppy', 'icon small');
      this.setAttribute('role', 'img');
    }
    this._off = store.watch('drive', d => {
      let s = d?.led in WORDS ? d.led : 'off';
      if (d?.led === 'saving') s = d.present ? 'blue' : 'off';
      this.setAttribute('state', s);
      this.setAttribute('aria-label', `Drive light: ${WORDS[s]}`);
    });
  }
  disconnectedCallback() { this._off?.(); }
}

customElements.get('ard-led') || customElements.define('ard-led', ArdLed);
