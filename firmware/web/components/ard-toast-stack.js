// <ard-toast-stack></ard-toast-stack> (one, in index.html). Use toast() from core/ui.js.
// Toasts at the bottom right, read out politely by screen readers. Info toasts go after 5 s;
// errors stay until closed. At most five at once (the oldest goes).
import { esc } from '../core/ui.js';

class ArdToastStack extends HTMLElement {
  connectedCallback() {
    this.setAttribute('aria-live', 'polite');
    this.setAttribute('role', 'status');
  }

  add(text, level = 'info', timeout = 5000) {
    const t = document.createElement('div');
    t.className = `toast ${level === 'error' ? 'error' : 'info'}`;
    t.innerHTML = `<p>${esc(text)}</p><button type="button" class="btn" data-tip="Close this message." aria-label="Close">×</button>`;
    t.querySelector('button').addEventListener('click', () => t.remove());
    this.append(t);
    while (this.children.length > 5) this.firstElementChild.remove();
    if (timeout > 0) setTimeout(() => t.remove(), timeout);
    return t;
  }
}

customElements.get('ard-toast-stack') || customElements.define('ard-toast-stack', ArdToastStack);
