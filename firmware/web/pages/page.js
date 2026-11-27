// page.js - the base class of every page (docs/WEB_UI.md).
//
//   import Page from './page.js';
//   export default class extends Page {
//     render(root) { root.innerHTML = `...`; }              // once, the first time it's shown
//     onShow(params) { this.watch('drive', d => ...); }    // every time: refetch data, watch the store
//     onHide() {}                                          // optional
//   }
//
// params: the path after the page id (/settings/wifi -> ['wifi']), plus params.query (URLSearchParams).
// Watches made with this.watch() end when the page is hidden, so make them in onShow().
// A page that lives on (re-shown after a reconnect) gets onShow again, so it refetches.
import * as api from '../core/api.js';
import { store } from '../core/store.js';

export default class Page {
  title = '';  // the window title; defaults to the menu title

  constructor() {
    this.api = api;
    this.store = store;
    this._offs = [];
  }

  render(_root) {}
  onShow(_params) {}
  onHide() {}

  /** store.watch() that stops when the page is hidden. */
  watch(path, fn, opts) {
    const off = store.watch(path, fn, opts);
    this._offs.push(off);
    return off;
  }

  /** Changes the window title. */
  setTitle(t) {
    this.title = t;
    if (this.window) this.window.setAttribute('title', t);
    document.title = `${t} – Retro Amiga Drive`;
  }

  _hide() {
    for (const off of this._offs.splice(0)) off();
    this.onHide();
  }
}
