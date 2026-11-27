// <ard-settings-form group="drive" skip="net.allow"></ard-settings-form>
// One settings group, drawn from the firmware's schema (GET /api/settings), so a new firmware
// setting appears with no front-end work. Each change is saved on its own (PATCH, one key):
// switches, sliders and cycle gadgets 500 ms after the last change; text, password and list
// fields when you press Enter or leave the field (saving half a Wi-Fi name would make the drive
// try to join it). "Saved ✓" confirms; an error shows under the field and the old value comes
// back. Advanced settings hide behind "Show advanced settings". skip: keys a page panel draws
// itself. Fires 'rendered' after drawing its fields (a panel can then add to them).
//
// Other modules can veto a save: addSaveCheck(key, async (value, def) => true to go ahead),
// e.g. a warning before an allowlist change would lock this browser out.
import { get, patch, post } from '../core/api.js';
import { store } from '../core/store.js';
import { debounce, esc, requester, toast } from '../core/ui.js';

let cache = null, cacheRev, inflight = null;

/** The settings schema and values, fetched again when the drive's settings revision changes. */
export function loadSettings(force = false) {
  const rev = store.get('rev.settings');
  if (!force && cache && (rev === undefined || rev === cacheRev)) return Promise.resolve(cache);
  if (!inflight) {
    inflight = get('/api/settings')
      .then(s => { cache = s; cacheRev = rev; return s; })
      .finally(() => { inflight = null; });
  }
  return inflight;
}

const checks = new Map();
export function addSaveCheck(key, fn) { checks.set(key, fn); }

const ADV_KEY = 'ard.advanced';
const readAdv = () => { try { return localStorage.getItem(ADV_KEY) === '1'; } catch { return false; } };
const writeAdv = on => { try { localStorage.setItem(ADV_KEY, on ? '1' : '0'); } catch { /* private mode */ } };

const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);

function describeDefault(d) {
  if (d.type === 'bool') return d.default ? 'on' : 'off';
  if (d.type === 'enum') return d.options.find(o => o.value === d.default)?.label ?? d.default;
  if (d.type === 'list') return d.default?.length ? d.default.join(', ') : 'empty';
  if (d.type === 'int') return `${d.default}${d.unit ? ' ' + d.unit : ''}`;
  return d.default === '' ? 'empty' : `"${d.default}"`;
}

/** The gadget for one setting: {el, def, get(), set(v), pending, focused()}. */
function makeField(def, form) {
  const el = document.createElement('ard-field');
  el.setAttribute('label', def.label);
  el.setAttribute('tip', def.tip);
  el.dataset.key = def.key;
  const lbl = esc(def.label);
  let control = '';
  switch (def.type) {
    case 'bool': control = `<ard-toggle data-tip-ok aria-label="${lbl}"></ard-toggle>`; break;
    case 'int':
      control = `<ard-slider data-tip-ok label="${lbl}" min="${def.min}" max="${def.max}" step="${def.step || 1}" unit="${esc(def.unit || '')}"></ard-slider>`;
      break;
    case 'enum':
      control = def.options.length <= 4
        ? `<ard-cycle data-tip-ok label="${lbl}"></ard-cycle>`
        : `<span class="select-wrap"><select data-tip-ok>${def.options.map(o => `<option value="${esc(o.value)}">${esc(o.label)}</option>`).join('')}</select></span>`;
      break;
    case 'text': control = `<textarea data-tip-ok maxlength="${def.maxLen || ''}" spellcheck="false"></textarea>`; break;
    case 'secret':
      control = `<input type="password" data-tip-ok autocomplete="new-password" maxlength="${def.maxLen || ''}" placeholder="Type a new one to change it">
        <ard-button class="clear" tip="Remove the saved ${lbl.toLowerCase()}. The drive forgets it.">Clear</ard-button>`;
      break;
    case 'list':
      control = `<div class="list-edit"></div><ard-button class="add" tip="Add another entry to this list.">Add</ard-button>`;
      break;
    default:
      control = `<input type="text" data-tip-ok maxlength="${def.maxLen || ''}" autocomplete="off" spellcheck="false" autocapitalize="off">`;
  }
  el.innerHTML = control;
  form.querySelector(def.advanced ? '.adv-fields' : '.fields').append(el);  // connects: ard-field wraps it

  const status = el.status;
  if (def.session) status.insertAdjacentHTML('beforeend', `<span class="badge" data-tip="This setting goes back to its default when the drive restarts.">until restart</span>`);
  if (def.restart) status.insertAdjacentHTML('beforeend', `<span class="badge" data-tip="The drive uses a new value after its next restart.">needs a restart</span>`);
  if (def.type === 'secret') status.insertAdjacentHTML('beforeend', `<span class="badge secret-state" data-tip="Whether a value is saved. The drive never shows it."></span>`);
  if (def.type !== 'secret') {
    status.insertAdjacentHTML('beforeend', `<ard-button class="def" tip="Put this setting back to its default (${esc(describeDefault(def))}).">Default</ard-button>`);
  }

  const f = { el, def, pending: false };
  const ctl = el.control;
  const q = s => ctl.querySelector(s);
  const commitSoon = debounce(() => form._save(f, f.get()), 500);
  const commitNow = () => { commitSoon.cancel(); form._save(f, f.get()); };
  const touched = immediate => { f.pending = true; immediate ? commitNow() : commitSoon(); };

  switch (def.type) {
    case 'bool': {
      const t = q('ard-toggle');
      f.get = () => t.checked; f.set = v => { t.checked = !!v; };
      t.addEventListener('change', () => touched(false));
      break;
    }
    case 'int': {
      const s = q('ard-slider');
      f.get = () => s.value; f.set = v => { s.value = v; };
      s.addEventListener('input', () => touched(false));
      s.addEventListener('change', () => touched(false));
      break;
    }
    case 'enum': {
      const c = q('ard-cycle'), sel = q('select');
      if (c) { c.options = def.options; f.get = () => c.value; f.set = v => { c.value = v; }; c.addEventListener('change', () => touched(false)); }
      else { f.get = () => sel.value; f.set = v => { sel.value = v; }; sel.addEventListener('change', () => touched(false)); }
      break;
    }
    case 'secret': {
      const i = q('input'), badge = status.querySelector('.secret-state'), clear = q('.clear');
      f.get = () => i.value;
      f.set = v => {
        const set = !!(v && v.set);
        badge.textContent = set ? 'set' : 'not set';
        clear.hidden = !set;
        i.value = '';
      };
      i.addEventListener('change', () => { if (i.value) touched(true); });
      i.addEventListener('keydown', e => { if (e.key === 'Enter') { e.preventDefault(); if (i.value) touched(true); } });
      clear.addEventListener('click', async () => {
        if (!await requester({ title: def.label, text: `Remove the saved ${def.label.toLowerCase()}? The drive forgets it.`,
                               ok: 'Remove', okTip: `Remove the saved ${def.label.toLowerCase()}.`, danger: true })) return;
        f.pending = true;
        form._save(f, null);
      });
      break;
    }
    case 'list': {
      const box = q('.list-edit');
      const row = v => {
        const r = document.createElement('div');
        r.className = 'row';
        r.innerHTML = `<input type="text" data-tip-ok maxlength="${def.maxLen || ''}" autocomplete="off" spellcheck="false" autocapitalize="off" aria-label="${lbl}" value="${esc(v)}">
          <ard-button class="remove" tip="Remove this entry from the list.">Remove</ard-button>`;
        r.querySelector('input').addEventListener('change', () => touched(true));
        r.querySelector('input').addEventListener('keydown', e => { if (e.key === 'Enter') { e.preventDefault(); e.target.blur(); } });
        r.querySelector('.remove').addEventListener('click', () => { r.remove(); touched(true); });
        return r;
      };
      f.get = () => [...box.querySelectorAll('input')].map(i => i.value.trim()).filter(Boolean);
      f.set = v => { box.replaceChildren(...(v || []).map(row)); };
      q('.add').addEventListener('click', () => { const r = row(''); box.append(r); r.querySelector('input').focus(); });
      break;
    }
    default: {
      const i = q('input, textarea');
      f.get = () => i.value; f.set = v => { i.value = v ?? ''; };
      i.addEventListener('change', () => touched(true));
      if (i.tagName === 'INPUT') i.addEventListener('keydown', e => { if (e.key === 'Enter') { e.preventDefault(); i.blur(); } });
    }
  }
  f.focused = () => el.contains(document.activeElement);
  f.showDefault = () => { const b = status.querySelector('.def'); if (b) b.hidden = same(def.value, def.default); };
  status.querySelector('.def')?.addEventListener('click', () => { f.pending = true; form._save(f, null); });
  f.set(def.value);
  f.showDefault();
  return f;
}

class ArdSettingsForm extends HTMLElement {
  connectedCallback() {
    if (!this._ready) {
      this._ready = true;
      this.innerHTML = `
        <div class="banner restart-banner" role="status" hidden>
          <span>Restart the drive for this change to take effect.</span>
          <ard-button class="restart" tip="Restart the drive now. Disk changes are saved first.">Restart now</ard-button>
        </div>
        <p class="loading muted">Loading settings…</p>
        <div class="fields"></div>
        <div class="advanced" hidden>
          <ard-toggle class="advanced-toggle" label="Show advanced settings" tip="Show the settings most people never need to change."></ard-toggle>
          <div class="adv-fields" hidden></div>
        </div>`;
      this.querySelector('.restart').addEventListener('click', () => this._restart());
      const adv = this.querySelector('.advanced-toggle');
      adv.checked = readAdv();
      adv.addEventListener('change', () => { writeAdv(adv.checked); this.querySelector('.adv-fields').hidden = !adv.checked; });
      this._load();
    }
    this._unwatch = store.watch('rev.settings', () => this._refresh(), { now: false });
  }

  disconnectedCallback() { this._unwatch?.(); }

  async _load() {
    try {
      this._render(await loadSettings());
    } catch (e) {
      const p = this.querySelector('.loading');
      p.innerHTML = `${esc(e.message)} <ard-button tip="Try loading the settings again.">Try again</ard-button>`;
      p.querySelector('ard-button').addEventListener('click', () => { p.textContent = 'Loading settings…'; this._load(); });
    }
  }

  _render(schema) {
    const defs = this._defs(schema);
    this.querySelector('.loading')?.remove();
    this.querySelector('.fields').replaceChildren();
    this.querySelector('.adv-fields').replaceChildren();
    this._keys = defs.map(d => d.key).join();
    this._fields = new Map(defs.map(d => [d.key, makeField({ ...d }, this)]));
    if (!defs.length) this.querySelector('.fields').innerHTML = '<p class="empty muted">There are no settings in this group yet.</p>';
    const hasAdv = defs.some(d => d.advanced);
    this.querySelector('.advanced').hidden = !hasAdv;
    this.querySelector('.adv-fields').hidden = !this.querySelector('.advanced-toggle').checked;
    this.querySelector('.restart-banner').hidden = !schema.restartNeeded;
    this.dispatchEvent(new CustomEvent('rendered'));
  }

  /** This group's settings, in order, without the skipped keys. */
  _defs(schema) {
    const group = this.getAttribute('group');
    const skip = new Set((this.getAttribute('skip') || '').split(',').map(k => k.trim()).filter(Boolean));
    return schema.settings.filter(s => s.group === group && !skip.has(s.key)).sort((a, b) => (a.order ?? 0) - (b.order ?? 0));
  }

  /** The gadget of one setting (after 'rendered'), e.g. to add a warning under it. */
  field(key) { return this._fields?.get(key)?.el || null; }

  /** The drive's settings changed (here or elsewhere): show the new values, unless being edited. */
  async _refresh() {
    if (!this._fields) return;
    let s;
    try { s = await loadSettings(); } catch { return; }
    const defs = this._defs(s);
    if (defs.map(d => d.key).join() !== this._keys) { this._render(s); return; }
    for (const d of defs) {
      const f = this._fields.get(d.key);
      if (!f || f.pending || f.focused()) continue;
      f.def.value = d.value;
      f.set(d.value);
      f.showDefault();
    }
    if (s.restartNeeded) this.querySelector('.restart-banner').hidden = false;
  }

  async _save(f, value) {
    const { def, el } = f;
    try {
      if (checks.has(def.key) && value !== null && !(await checks.get(def.key)(value, def))) {
        f.set(def.value);
        return;
      }
      el.setError('');
      const r = await patch('/api/settings', { [def.key]: value });
      def.value = def.type === 'secret' ? { set: value !== null && value !== '' } : value === null ? def.default : value;
      if (value === null || def.type === 'secret') f.set(def.value);
      f.showDefault();
      el.flashSaved();
      if (r.restart || r.restartNeeded) this.querySelector('.restart-banner').hidden = false;
    } catch (e) {
      el.setError(e.detail?.[def.key] || e.message);
      f.set(def.value);
      f.showDefault();
    } finally {
      f.pending = false;
    }
  }

  async _restart() {
    if (!await requester({ title: 'Restart', text: 'Restart the drive now? Disk changes are saved first. The emulator loses the drive for about 10 seconds.',
                           ok: 'Restart', okTip: 'Restart the drive now.' })) return;
    const b = this.querySelector('.restart');
    b.busy = true;
    try {
      const r = await post('/api/system/restart', {}, { timeout: 40000 });
      toast(r.message || 'The drive is restarting.');
      this.querySelector('.restart-banner').hidden = true;
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }
}

customElements.get('ard-settings-form') || customElements.define('ard-settings-form', ArdSettingsForm);
