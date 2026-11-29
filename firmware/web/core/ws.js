// ws.js - the live connection to the drive (WS /ws, docs/web-api.md §5).
//  - Reconnects with backoff (0.5 s, doubling to 5 s).
//  - While the WebSocket is down, polls GET /api/state so the screen bar stays current. With
//    ?mock=1 (tools/webdev.py --mock) it only polls.
//  - Shows the Guru Meditation band when nothing has come from the drive for 3 s (no WebSocket
//    message and no answer to any request), and announces 'reconnect' when contact returns (the
//    shell then reloads the whole page: the drive may have new firmware). The drive sends its `sys` state every 2 s, so silence means it's gone: a
//    restarting drive never closes its sockets, and the browser would wait minutes for TCP to
//    notice. After 2 s of silence the page pings; after 4.5 s it drops the socket and reconnects.
//  - live(name) asks for a provider at its fast rate while something shows it (a live meter).
//  - cmd(line) runs a console line: over the WebSocket when it's open, else POST /api/console.
import { api, contactAge, dev, noteContact, post } from './api.js';
import { store } from './store.js';
import { guru, toast } from './ui.js';

const handlers = new Map();  // type -> Set(fn)
let sock = null, open = false, backoff = 500, pollTimer = 0;
let nextId = 1, guruShown = false, firstFw = null, pinged = false;
const pending = new Map();  // cmd id -> {resolve, reject, timer}
const watched = new Map();  // provider name -> how many want it fast

function sendWatch() {
  if (!open) return;  // sent again on (re)connecting
  try { sock.send(JSON.stringify({ t: 'watch', names: [...watched.keys()] })); } catch { /* closing */ }
}

/**
 * Asks the drive for a state provider at its fast rate (only providers that have one: touch,
 * leds). Returns a function that stops asking; call it when the page or dialog is gone.
 */
export function live(name) {
  watched.set(name, (watched.get(name) || 0) + 1);
  if (watched.get(name) === 1) sendWatch();
  let done = false;
  return () => {
    if (done) return;
    done = true;
    const n = watched.get(name) - 1;
    if (n > 0) watched.set(name, n);
    else { watched.delete(name); sendWatch(); }
  };
}

/** on('log' | 'job' | 'rfid' | 'toast' | 'hello' | 'reconnect' | 'open' | 'close', fn) -> off(). */
export function on(type, fn) {
  if (!handlers.has(type)) handlers.set(type, new Set());
  handlers.get(type).add(fn);
  return () => handlers.get(type).delete(fn);
}
function emit(type, msg) {
  for (const fn of handlers.get(type) || []) {
    try { fn(msg); } catch (e) { console.error('ws handler', type, e); }
  }
}

export const isOpen = () => open;

function poll() {
  clearTimeout(pollTimer);
  if (open) return;
  api('/api/state', { timeout: 4000 })
    .then(s => store.apply(s, true))
    .catch(() => {})
    .finally(() => { if (!open) pollTimer = setTimeout(poll, dev.mock ? 1000 : 1500); });
}

function connect() {
  const host = dev.ws || location.host;
  try {
    sock = new WebSocket(`ws://${host}/ws`);
  } catch {
    scheduleReconnect();
    return;
  }
  sock.onopen = () => {
    open = true;
    backoff = 500;
    noteContact();
    clearTimeout(pollTimer);
    sock.send(JSON.stringify({ t: 'sub', topics: ['state', 'log', 'job', 'toast', 'rfid'] }));
    if (watched.size) sendWatch();
    emit('open');
  };
  sock.onmessage = ev => {
    noteContact();
    pinged = false;
    let m;
    try { m = JSON.parse(ev.data); } catch { return; }
    switch (m.t) {
      case 'hello':
        // A firmware update changes the web UI too: load the new one.
        if (firstFw && m.fw && m.fw !== firstFw) { location.reload(); return; }
        firstFw = firstFw || m.fw;
        if (m.rev) store.apply({ rev: m.rev });
        emit('hello', m);
        break;
      case 'state': store.apply(m.d || {}, !!m.full); break;
      case 'cmdout': {
        const p = pending.get(m.id);
        if (p) { clearTimeout(p.timer); pending.delete(m.id); p.resolve(m); }
        break;
      }
      case 'toast': toast(m.text, { level: m.level === 'error' ? 'error' : 'info' }); emit('toast', m); break;
      case 'pong': break;
      default: emit(m.t, m);  // log, job, rfid, and types added later
    }
  };
  sock.onclose = closed;
}

function closed() {
  const was = open;
  open = false;
  if (sock) sock.onopen = sock.onmessage = sock.onclose = null;
  sock = null;
  if (was) emit('close');
  for (const [id, p] of pending) { clearTimeout(p.timer); p.reject(new Error('The connection to the drive was lost.')); pending.delete(id); }
  poll();
  scheduleReconnect();
}

/** Gives up on a socket that has gone silent (its far end vanished without closing it). */
function drop() {
  const s = sock;
  closed();
  try { s?.close(); } catch { /* already closing */ }
}

function scheduleReconnect() {
  setTimeout(connect, backoff);
  backoff = Math.min(backoff * 2, 5000);
}

function watchContact() {
  const quiet = contactAge();
  if (open && quiet > 2000 && !pinged) { pinged = true; try { sock.send('{"t":"ping"}'); } catch { /* closing */ } }
  if (open && quiet > 4500) drop();
  // Lost: nothing from the drive for 3 s, over the WebSocket or otherwise.
  const lost = quiet > 3000;
  if (lost && !guruShown) { guruShown = true; guru(true); }
  if (!lost && guruShown) { guruShown = false; guru(false); emit('reconnect'); }
}

/** Starts the connection (or, with ?mock=1, polling only). */
export function start() {
  noteContact();  // starting counts as contact: the Guru waits 3 s for the first answer
  setInterval(watchContact, 500);
  if (dev.mock) { poll(); return; }
  connect();
  poll();
}

/**
 * Runs a console line on the drive. Resolves {ok, text} (as POST /api/console). Over the
 * WebSocket when open, so the reply comes back on the same connection; else over HTTP.
 */
export function cmd(line, timeoutMs = 30000) {
  if (!open) return post('/api/console', { line }, { timeout: timeoutMs });
  return new Promise((resolve, reject) => {
    const id = nextId++;
    const timer = setTimeout(() => { pending.delete(id); reject(new Error("The drive didn't answer in time.")); }, timeoutMs);
    pending.set(id, { resolve, reject, timer });
    sock.send(JSON.stringify({ t: 'cmd', id, line }));
  }).then(m => {
    if (m.busy) throw new Error('The drive is busy. Try again in a moment.');
    return m;
  });
}
