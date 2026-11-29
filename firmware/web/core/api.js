// api.js - talks to the drive's JSON API (docs/web-api.md): adds X-ARD to state-changing
// requests, sends and reads JSON, turns failures into plain-language errors, and times out.

/** Developer query parameters (tools/webdev.py): ?ws=<ip> and ?mock=1, kept on every link. */
export const dev = (() => {
  const p = new URLSearchParams(location.search);
  const keep = new URLSearchParams();
  for (const k of ['ws', 'mock']) if (p.get(k)) keep.set(k, p.get(k));
  return { ws: p.get('ws') || '', mock: !!p.get('mock'), query: keep.toString() ? '?' + keep : '' };
})();

export class ApiError extends Error {
  constructor(status, code, message, detail) {
    super(message);
    this.status = status;
    this.code = code;
    this.detail = detail || null;
  }
}

const PLAIN = {
  0: "The drive can't be reached. Check it's switched on and on the same network.",
  403: 'The drive refused this request.',
  404: "The drive doesn't know that.",
  413: "That's too big for the drive.",
  503: 'The drive is busy. Try again in a moment.',
};

let lastContact = 0;
/** Time (performance.now()) of the last answer from the drive, of any status. */
export const contactAge = () => (lastContact ? performance.now() - lastContact : Infinity);
export const noteContact = () => { lastContact = performance.now(); };

/**
 * api(path, {method, body, timeout}) -> the reply's JSON. Throws ApiError with a message for
 * the user. body: an object (sent as JSON). keepalive: the request still goes out while the page
 * is being closed.
 */
export async function api(path, { method = 'GET', body, timeout = 15000, headers = {}, keepalive = false } = {}) {
  const h = { Accept: 'application/json', ...headers };
  if (method !== 'GET' && method !== 'HEAD') h['X-ARD'] = '1';
  if (body !== undefined) h['Content-Type'] = 'application/json';
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), timeout);
  let r;
  try {
    r = await fetch(path, { method, headers: h, body: body === undefined ? undefined : JSON.stringify(body), signal: ctl.signal, cache: 'no-store', keepalive });
  } catch (e) {
    throw e.name === 'AbortError'
      ? new ApiError(0, 'timeout', "The drive didn't answer in time. Check it's switched on and on the network.")
      : new ApiError(0, 'offline', PLAIN[0]);
  } finally {
    clearTimeout(timer);
  }
  noteContact();
  const text = await r.text();
  let data = null;
  try { data = text ? JSON.parse(text) : {}; } catch { data = null; }
  if (!r.ok) {
    const msg = data?.message || PLAIN[r.status] || `The drive answered with an error (${r.status}).`;
    throw new ApiError(r.status, data?.error || 'http', msg, data?.detail);
  }
  if (data === null) throw new ApiError(r.status, 'bad_reply', "The drive's answer couldn't be read.");
  return data;
}

export const get = (path, o) => api(path, o);
export const post = (path, body = {}, o) => api(path, { ...o, method: 'POST', body });
export const patch = (path, body, o) => api(path, { ...o, method: 'PATCH', body });
export const put = (path, body, o) => api(path, { ...o, method: 'PUT', body });
export const del = (path, o) => api(path, { ...o, method: 'DELETE' });

/**
 * Sends a file (or Blob) as the raw request body with upload progress, e.g. a disk image.
 * upload(path, file, {method, onProgress(sent, total), signal}) -> the reply's JSON.
 */
export function upload(path, file, { method = 'POST', onProgress, signal, contentType = 'application/octet-stream' } = {}) {
  return new Promise((resolve, reject) => {
    const x = new XMLHttpRequest();
    x.open(method, path);
    x.setRequestHeader('X-ARD', '1');
    x.setRequestHeader('Content-Type', contentType);
    x.responseType = 'text';
    if (onProgress) x.upload.onprogress = e => onProgress(e.loaded, e.lengthComputable ? e.total : file.size);
    x.onload = () => {
      noteContact();
      let data = null;
      try { data = x.responseText ? JSON.parse(x.responseText) : {}; } catch { data = null; }
      if (x.status >= 200 && x.status < 300 && data) resolve(data);
      else reject(new ApiError(x.status, data?.error || 'http', data?.message || PLAIN[x.status] || `Upload failed (${x.status}).`, data?.detail));
    };
    x.onerror = () => reject(new ApiError(0, 'offline', PLAIN[0]));
    x.onabort = () => reject(new ApiError(0, 'aborted', 'The upload was stopped.'));
    signal?.addEventListener('abort', () => x.abort());
    x.send(file);
  });
}
