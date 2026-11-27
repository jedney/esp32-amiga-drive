// store.js - the drive's live state (the WebSocket's state providers, docs/web-api.md §5) plus
// data the UI caches (the menu manifest). Watch a path ("drive.led", "net", "sys.heapMin") and
// get called when its value changes.

const state = {};
const watchers = new Set();

function at(path) {
  let v = state;
  for (const k of path.split('.')) {
    if (v == null) return undefined;
    v = v[k];
  }
  return v;
}

const fingerprint = v => (v !== null && typeof v === 'object' ? JSON.stringify(v) : v);

function notify() {
  for (const w of [...watchers]) {
    const v = at(w.path);
    const f = fingerprint(v);
    if (f !== w.last) {
      w.last = f;
      try { w.fn(v, w.path); } catch (e) { console.error('store watcher', w.path, e); }
    }
  }
}

export const store = {
  /** The value at a path, e.g. get('drive.present'). */
  get: at,
  /** Applies a `state` message: {provider: {...}} replaces those providers; full = drop the rest. */
  apply(d, full = false) {
    if (full) for (const k of Object.keys(state)) if (!(k in d) && !k.startsWith('_')) delete state[k];
    Object.assign(state, d);
    notify();
  },
  /** Sets one top-level entry (UI data, e.g. '_ui' for the manifest). */
  set(key, value) {
    state[key] = value;
    notify();
  },
  /**
   * Calls fn(value) now (unless now = false) and whenever the value at `path` changes.
   * Returns a function that stops watching.
   */
  watch(path, fn, { now = true } = {}) {
    const w = { path, fn, last: now ? Symbol('unset') : fingerprint(at(path)) };
    watchers.add(w);
    if (now) { w.last = fingerprint(at(path)); try { fn(at(path), path); } catch (e) { console.error(e); } }
    return () => watchers.delete(w);
  },
};

/** A tiny signal: s.value reads and writes, s.subscribe(fn) is called on every change. */
export function signal(initial) {
  let v = initial;
  const subs = new Set();
  return {
    get value() { return v; },
    set value(n) { if (n !== v) { v = n; for (const f of [...subs]) f(v); } },
    subscribe(fn) { subs.add(fn); return () => subs.delete(fn); },
  };
}
