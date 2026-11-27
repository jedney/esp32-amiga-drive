// <ard-progress label="Uploading Lemmings.adf"></ard-progress>
//   p.update(doneBytes, totalBytes)  -> bar, "45 %", speed and time left
//   p.done('Finished')
import { esc, formatBytes, formatDuration } from '../core/ui.js';

class ArdProgress extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    this.innerHTML = `<div class="label">${esc(this.getAttribute('label') || '')}</div>
      <div class="bar" role="progressbar" aria-valuemin="0" aria-valuemax="100" aria-valuenow="0"><i></i></div>
      <div class="meta"><span class="pct">0 %</span><span class="speed"></span><span class="eta"></span></div>`;
    this._t0 = performance.now();
    this._speed = 0;
    this._last = null;
  }

  set label(t) { const l = this.querySelector('.label'); if (l) l.textContent = t; }

  update(done, total) {
    const now = performance.now();
    const pct = total > 0 ? Math.min(1, done / total) : 0;
    if (this._last) {
      const dt = (now - this._last.t) / 1000;
      if (dt > 0.25) {
        const inst = (done - this._last.d) / dt;
        this._speed = this._speed ? this._speed * 0.7 + inst * 0.3 : inst;  // smoothed
        this._last = { t: now, d: done };
      }
    } else {
      this._last = { t: now, d: done };
    }
    this.querySelector('.bar').style.setProperty('--pct', pct);
    this.querySelector('.bar').setAttribute('aria-valuenow', String(Math.round(pct * 100)));
    this.querySelector('.pct').textContent = `${Math.round(pct * 100)} %`;
    this.querySelector('.speed').textContent = this._speed > 0 ? `${formatBytes(Math.round(this._speed))}/s` : '';
    const left = this._speed > 0 ? (total - done) / this._speed : 0;
    this.querySelector('.eta').textContent = left > 0.5 ? `${formatDuration(left)} left` : '';
  }

  done(text = 'Done') {
    this.querySelector('.bar').style.setProperty('--pct', 1);
    this.querySelector('.pct').textContent = text;
    this.querySelector('.speed').textContent = this.querySelector('.eta').textContent = '';
  }
}

customElements.get('ard-progress') || customElements.define('ard-progress', ArdProgress);
