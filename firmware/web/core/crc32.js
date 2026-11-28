// crc32.js - CRC32 (IEEE 802.3, as zip, TOSEC and the catalogue use), table-driven.
//   crc32(bytes) -> number; crc32(more, previous) continues; crcHex(n) -> "1a2b3c4d".

const TABLE = (() => {
  const t = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1;
    t[i] = c >>> 0;
  }
  return t;
})();

/** CRC32 of a Uint8Array, continuing from `crc` (0 to start). */
export function crc32(bytes, crc = 0) {
  let c = ~crc >>> 0;
  for (let i = 0, n = bytes.length; i < n; i++) c = TABLE[(c ^ bytes[i]) & 0xFF] ^ (c >>> 8);
  return ~c >>> 0;
}

export const crcHex = c => (c >>> 0).toString(16).padStart(8, '0');
