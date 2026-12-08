// <ard-window title="Settings"> ... </ard-window>
// Workbench window chrome: a title bar with the close gadget on the left (it closes the window,
// leaving the desktop) and the depth gadget on the right (decorative), a drag bar, and a content
// area that scrolls inside the window (the screen itself never scrolls). Children with
// slot="toolbar" go into a toolbar under the title bar.
import { esc } from '../core/ui.js';
import { closeToDesktop } from '../core/router.js';

class ArdWindow extends HTMLElement {
  static observedAttributes = ['title'];

  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const kids = [...this.childNodes];
    this.innerHTML = `
      <div class="win-titlebar">
        <button type="button" class="gadget close" aria-label="Close" data-tip="Close this window. Its icon stays on the desktop."></button>
        <h1 class="win-title">${esc(this.getAttribute('title') || '')}</h1>
        <span class="win-drag" aria-hidden="true"></span>
        <span class="gadget zoom" aria-hidden="true"></span>
        <span class="gadget depth" aria-hidden="true"></span>
      </div>
      <div class="win-toolbar"></div>
      <div class="win-body"></div>`;
    const toolbar = this.querySelector('.win-toolbar'), body = this.querySelector('.win-body');
    for (const k of kids) (k.nodeType === 1 && k.getAttribute('slot') === 'toolbar' ? toolbar : body).append(k);
    this.querySelector('.gadget.close').addEventListener('click', () => {
      if (this.dispatchEvent(new CustomEvent('close', { cancelable: true }))) closeToDesktop();
    });
    // The title attribute would also show as the browser's own tooltip: keep it as data only.
    this._title = this.getAttribute('title') || '';
    this.removeAttribute('title');
  }

  attributeChangedCallback(name, _old, value) {
    if (name !== 'title' || value === null) return;
    this._title = value;
    const h = this.querySelector(':scope > .win-titlebar .win-title');
    if (h) { h.textContent = value; this.removeAttribute('title'); }
  }

  get heading() { return this._title || ''; }
  set heading(v) { this.setAttribute('title', v); }
  get body() { return this.querySelector(':scope > .win-body'); }
  get toolbar() { return this.querySelector(':scope > .win-toolbar'); }
}

customElements.get('ard-window') || customElements.define('ard-window', ArdWindow);
