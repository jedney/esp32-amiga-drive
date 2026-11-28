// <ard-dropzone tip="Drop disk images here to add them." accept=".adf,.adz,.zip" label="Drop disk images here"></ard-dropzone>
// A drag-and-drop target for files and whole folders; a click or Enter opens the file picker.
// Fires 'files' with detail {files: [{file, path}]} (path includes the folders it came from).
import { esc, icon } from '../core/ui.js';

async function walk(entry, prefix, out) {
  if (entry.isFile) {
    await new Promise(res => entry.file(f => { out.push({ file: f, path: prefix + f.name }); res(); }, res));
  } else if (entry.isDirectory) {
    const reader = entry.createReader();
    for (;;) {
      const batch = await new Promise(res => reader.readEntries(res, () => res([])));
      if (!batch.length) break;
      for (const e of batch) await walk(e, `${prefix}${entry.name}/`, out);
    }
  }
}

/** The files of a drop (DataTransfer), whole folders walked: [{file, path}]. */
export async function filesFromDrop(dt) {
  const items = [...(dt?.items || [])];
  const out = [];
  if (items.length && items[0].webkitGetAsEntry) {
    const entries = items.map(i => i.webkitGetAsEntry()).filter(Boolean);
    for (const en of entries) await walk(en, '', out);
  } else {
    for (const f of dt?.files || []) out.push({ file: f, path: f.name });
  }
  return out;
}

class ArdDropzone extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    const accept = this.getAttribute('accept') || '';
    this.innerHTML = `<div class="drop" role="button" tabindex="0" data-tip-ok>
        ${icon(this.getAttribute('icon') || 'disk')}
        <span>${esc(this.getAttribute('label') || 'Drop files here, or click to choose them')}</span>
      </div>
      <input type="file" data-tip-ok tabindex="-1" ${this.hasAttribute('single') ? '' : 'multiple'} ${accept ? `accept="${esc(accept)}"` : ''}>`;
    const drop = this.querySelector('.drop'), input = this.querySelector('input');
    drop.addEventListener('click', () => input.click());
    drop.addEventListener('keydown', e => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); input.click(); } });
    input.addEventListener('change', () => {
      this._emit([...input.files].map(f => ({ file: f, path: f.name })));
      input.value = '';
    });
    let depth = 0;
    this.addEventListener('dragenter', e => { if (e.dataTransfer?.types?.includes('Files')) { e.preventDefault(); depth++; this.setAttribute('over', ''); } });
    this.addEventListener('dragleave', () => { if (--depth <= 0) { depth = 0; this.removeAttribute('over'); } });
    this.addEventListener('dragover', e => { if (e.dataTransfer?.types?.includes('Files')) { e.preventDefault(); e.dataTransfer.dropEffect = 'copy'; } });
    this.addEventListener('drop', async e => {
      e.preventDefault();
      depth = 0;
      this.removeAttribute('over');
      this._emit(await filesFromDrop(e.dataTransfer));
    });
  }

  _emit(files) {
    if (files.length) this.dispatchEvent(new CustomEvent('files', { detail: { files }, bubbles: true }));
  }
}

customElements.get('ard-dropzone') || customElements.define('ard-dropzone', ArdDropzone);
