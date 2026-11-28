// zip.js - a small .zip reader: the central directory, stored and deflated entries (through the
// browser's DecompressionStream). Enough for disk images packed on a PC. Encrypted and zip64
// archives are refused with a plain message.
//   const entries = await readZip(file);   // [{name, size, read: async () => Uint8Array}]
//   gunzip(blob) -> Uint8Array              // .adz / .adf.gz

const u16 = (v, o) => v.getUint16(o, true);
const u32 = (v, o) => v.getUint32(o, true);

export class ZipError extends Error {}

async function inflate(bytes, format) {
  const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream(format));
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

/** Unpacks a gzip file (.adz, .adf.gz). */
export async function gunzip(blob) {
  try {
    return await inflate(await blob.arrayBuffer(), 'gzip');
  } catch {
    throw new ZipError("This file is damaged, or isn't really gzip-packed.");
  }
}

// IBM PC code page 437 (zip names without the UTF-8 flag): the printable ASCII range is the same.
function cp437(bytes) {
  let s = '';
  for (const b of bytes) s += b < 0x80 ? String.fromCharCode(b) : '_';
  return s;
}

export async function readZip(file) {
  const size = file.size;
  if (size < 22) throw new ZipError("This isn't a zip file.");
  // The end-of-central-directory record: in the last 64 KB + 22 bytes.
  const tailLen = Math.min(size, 65557);
  const tail = new DataView(await file.slice(size - tailLen).arrayBuffer());
  let eocd = -1;
  for (let i = tailLen - 22; i >= 0; i--) if (u32(tail, i) === 0x06054b50) { eocd = i; break; }
  if (eocd < 0) throw new ZipError("This isn't a zip file, or it is damaged.");
  const count = u16(tail, eocd + 10), cdSize = u32(tail, eocd + 12), cdOff = u32(tail, eocd + 16);
  if (count === 0xFFFF || cdSize === 0xFFFFFFFF || cdOff === 0xFFFFFFFF)
    throw new ZipError('This zip file uses the large-archive format (zip64), which the drive page can\'t open. Unpack it on your computer first.');
  if (cdOff + cdSize > size) throw new ZipError('This zip file is damaged.');
  const cd = new DataView(await file.slice(cdOff, cdOff + cdSize).arrayBuffer());
  const out = [];
  for (let p = 0, k = 0; k < count; k++) {
    if (p + 46 > cd.byteLength || u32(cd, p) !== 0x02014b50) throw new ZipError('This zip file is damaged.');
    const flags = u16(cd, p + 8), method = u16(cd, p + 10);
    const csize = u32(cd, p + 20), usize = u32(cd, p + 24);
    const nlen = u16(cd, p + 28), xlen = u16(cd, p + 30), clen = u16(cd, p + 32);
    const local = u32(cd, p + 42);
    const raw = new Uint8Array(cd.buffer, cd.byteOffset + p + 46, nlen);
    const name = flags & 0x800 ? new TextDecoder().decode(raw) : cp437(raw);
    p += 46 + nlen + xlen + clen;
    if (name.endsWith('/')) continue;  // a folder
    out.push({
      name, size: usize, encrypted: !!(flags & 1), method,
      async read() {
        if (this.encrypted) throw new ZipError(`${name} is password-protected in the zip file. Unpack it on your computer first.`);
        if (method !== 0 && method !== 8) throw new ZipError(`${name} is packed in a way the drive page can't unpack. Unpack it on your computer first.`);
        const lh = new DataView(await file.slice(local, local + 30).arrayBuffer());
        if (u32(lh, 0) !== 0x04034b50) throw new ZipError('This zip file is damaged.');
        const start = local + 30 + u16(lh, 26) + u16(lh, 28);
        const data = new Uint8Array(await file.slice(start, start + csize).arrayBuffer());
        if (method === 0) return data;
        try {
          return await inflate(data, 'deflate-raw');
        } catch {
          throw new ZipError(`${name} is damaged in the zip file.`);
        }
      },
    });
  }
  return out;
}
