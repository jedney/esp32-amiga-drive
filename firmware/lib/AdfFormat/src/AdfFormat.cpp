// AdfFormat.cpp - see AdfFormat.h.
#include "AdfFormat.h"

#include <string.h>

namespace adffmt {

namespace {

struct CrcTable {
  uint32_t t[256];
  CrcTable() {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      t[i] = c;
    }
  }
};

const CrcTable &table() {
  static const CrcTable t;
  return t;
}

inline uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

}  // namespace

uint32_t crc32(const void *data, size_t n, uint32_t crc) {
  const uint32_t *t = table().t;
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

}  // namespace adffmt
