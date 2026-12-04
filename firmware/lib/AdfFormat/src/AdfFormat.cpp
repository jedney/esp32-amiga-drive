// AdfFormat.cpp - see AdfFormat.h.
#include "AdfFormat.h"

#include <string.h>

namespace adffmt {

namespace {

// Built at compile time: constant data, so it takes no RAM of its own.
struct CrcTable {
  uint32_t t[256];
  constexpr CrcTable() : t{} {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      t[i] = c;
    }
  }
};

constexpr CrcTable CRC_TABLE;

inline uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

}  // namespace

uint32_t crc32(const void *data, size_t n, uint32_t crc) {
  const uint32_t *t = CRC_TABLE.t;
  const uint8_t *p = (const uint8_t *)data;
  crc = ~crc;
  while (n--) crc = t[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

Sha1::Sha1() : h_{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u} {}

void Sha1::block(const uint8_t *p) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
  for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | (~b & d);
      k = 0x5A827999u;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1u;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDCu;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6u;
    }
    const uint32_t t = rol(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rol(b, 30);
    b = a;
    a = t;
  }
  h_[0] += a;
  h_[1] += b;
  h_[2] += c;
  h_[3] += d;
  h_[4] += e;
}

void Sha1::update(const void *data, size_t n) {
  const uint8_t *p = (const uint8_t *)data;
  bytes_ += n;
  if (used_) {
    const size_t take = n < 64 - used_ ? n : 64 - used_;
    memcpy(buf_ + used_, p, take);
    used_ += take;
    p += take;
    n -= take;
    if (used_ < 64) return;
    block(buf_);
    used_ = 0;
  }
  for (; n >= 64; p += 64, n -= 64) block(p);
  memcpy(buf_, p, n);
  used_ = n;
}

void Sha1::finish(uint8_t digest[20]) {
  const uint64_t bits = bytes_ * 8;
  const uint8_t pad = 0x80;
  update(&pad, 1);
  const uint8_t zero[64] = {};
  update(zero, (used_ <= 56 ? 56 - used_ : 120 - used_));
  uint8_t len[8];
  for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
  update(len, 8);
  for (int i = 0; i < 5; i++)
    for (int k = 0; k < 4; k++) digest[4 * i + k] = (uint8_t)(h_[i] >> (24 - 8 * k));
}

std::string Sha1::hex() {
  uint8_t d[20];
  finish(d);
  return adffmt::hex(d, 20);
}

std::string hex(const uint8_t *p, size_t n) {
  static const char D[] = "0123456789abcdef";
  std::string s(2 * n, '0');
  for (size_t i = 0; i < n; i++) {
    s[2 * i] = D[p[i] >> 4];
    s[2 * i + 1] = D[p[i] & 15];
  }
  return s;
}

std::string crcHex(uint32_t crc) {
  const uint8_t b[4] = {(uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc};
  return hex(b, 4);
}

// ------------------------------------------------------------------ blank formatted disks
namespace {

constexpr uint32_t BLOCK = 512;
constexpr int32_t T_HEADER = 2, ST_ROOT = 1;
constexpr int HT_SIZE = 72;

void put32(uint8_t *b, int longIndex, uint32_t v) {
  uint8_t *p = b + longIndex * 4;
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
}

uint32_t get32(const uint8_t *b, int longIndex) {
  const uint8_t *p = b + longIndex * 4;
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// Header and bitmap blocks: the longs of the block sum to zero.
void checksum(uint8_t *b, int at) {
  put32(b, at, 0);
  uint32_t s = 0;
  for (int i = 0; i < 128; i++) s += get32(b, i);
  put32(b, at, (uint32_t)0 - s);
}

void putDate(uint8_t *b, int at, const AmigaDate &d) {
  put32(b, at, d.days);
  put32(b, at + 1, d.mins);
  put32(b, at + 2, d.ticks);
}

}  // namespace

AmigaDate amigaDate(int64_t t) {
  AmigaDate d;
  const int64_t EPOCH_1978 = 252460800;  // 1978-01-01T00:00:00Z
  if (t < EPOCH_1978) return d;
  const int64_t s = t - EPOCH_1978;
  d.days = (uint32_t)(s / 86400);
  const uint32_t r = (uint32_t)(s % 86400);
  d.mins = r / 60;
  d.ticks = (r % 60) * 50;
  return d;
}

std::string checkVolumeName(const std::string &utf8, std::string *latin1) {
  std::string o;
  for (size_t i = 0; i < utf8.size();) {
    const unsigned char c = (unsigned char)utf8[i];
    uint32_t cp;
    if (c < 0x80) {
      cp = c;
      i++;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size() && ((unsigned char)utf8[i + 1] & 0xC0) == 0x80) {
      cp = (uint32_t)(c & 0x1F) << 6 | ((unsigned char)utf8[i + 1] & 0x3F);
      i += 2;
    } else {
      return "The disk's name can only use Western European letters (Latin-1).";
    }
    if (cp > 0xFF) return "The disk's name can only use Western European letters (Latin-1).";
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return "The disk's name can't contain control characters.";
    if (cp == ':' || cp == '/') return "The disk's name can't contain ':' or '/'.";
    o += (char)cp;
  }
  if (o.empty()) return "The disk needs a name.";
  if (o.size() > 30) return "The disk's name can be at most 30 characters.";
  if (latin1) *latin1 = o;
  return "";
}

std::string formatAdf(uint8_t *buf, bool hd, uint8_t dosType, const std::string &volume, int64_t unixNow) {
  if (dosType > 3) return "The file system must be OFS, FFS, OFS-INTL or FFS-INTL.";
  std::string name;
  const std::string why = checkVolumeName(volume, &name);
  if (!why.empty()) return why;
  const uint32_t blocks = (hd ? HD_BYTES : DD_BYTES) / BLOCK;
  const uint32_t root = blocks / 2, bitmap = root + 1;
  memset(buf, 0, (size_t)blocks * BLOCK);

  // Boot block: "DOS" + type, the root block's number; the checksum stays 0 (not bootable).
  buf[0] = 'D';
  buf[1] = 'O';
  buf[2] = 'S';
  buf[3] = dosType;
  put32(buf, 2, root);

  const AmigaDate now = amigaDate(unixNow);
  uint8_t *r = buf + (size_t)root * BLOCK;
  put32(r, 0, (uint32_t)T_HEADER);
  put32(r, 3, HT_SIZE);
  put32(r, 78, 0xFFFFFFFFu);  // bm_flag: the bitmap is valid
  put32(r, 79, bitmap);       // bm_pages[0]
  putDate(r, 105, now);       // root alteration
  r[432] = (uint8_t)name.size();
  memcpy(r + 433, name.data(), name.size());
  putDate(r, 118, now);       // disk alteration
  putDate(r, 121, now);       // creation
  put32(r, 127, (uint32_t)ST_ROOT);
  checksum(r, 5);

  // Bitmap: one bit per block from block 2, 1 = free; the root and the bitmap are used.
  uint8_t *bm = buf + (size_t)bitmap * BLOCK;
  for (uint32_t b = 2; b < blocks; b++) {
    if (b == root || b == bitmap) continue;
    const uint32_t bit = b - 2;
    const int at = 1 + (int)(bit / 32);
    put32(bm, at, get32(bm, at) | 1u << (bit % 32));
  }
  checksum(bm, 0);
  return "";
}

bool parseDosType(const std::string &name, uint8_t *type) {
  static const char *const N[] = {"OFS", "FFS", "OFS-INTL", "FFS-INTL"};
  for (uint8_t i = 0; i < 4; i++) {
    const char *n = N[i];
    if (strlen(n) != name.size()) continue;
    bool same = true;
    for (size_t k = 0; k < name.size(); k++) {
      char c = name[k];
      if (c >= 'a' && c <= 'z') c = (char)(c - 32);
      same &= c == n[k];
    }
    if (same) {
      *type = i;
      return true;
    }
  }
  return false;
}

}  // namespace adffmt
