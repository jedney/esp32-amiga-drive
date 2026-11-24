// AmigaMfm.cpp - see AmigaMfm.h.
#include "AmigaMfm.h"

#include <string.h>

namespace amfm {

namespace {

constexpr int INFO = 0, LABEL = 8, HSUM = 40, DSUM = 48, DATA = 56;  // offsets after the syncs
constexpr int AFTER_SYNC_BYTES = DATA + 2 * SECTOR_BYTES;              // 1080

inline uint32_t be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
inline void putBe32(uint8_t *p, uint32_t v) {
  p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

// Odd/even split of n bytes into 2n MFM bytes with the clock bits still zero.
void splitOddEven(const uint8_t *in, int n, uint8_t *out) {
  for (int i = 0; i < n; i++) {
    out[i] = (in[i] >> 1) & 0x55;
    out[n + i] = in[i] & 0x55;
  }
}

// Reads 8 bits starting at bit position pos.
inline uint8_t byteAt(const uint8_t *bits, uint32_t pos) {
  uint32_t b = pos >> 3, s = pos & 7;
  if (!s) return bits[b];
  return (uint8_t)((bits[b] << s) | (bits[b + 1] >> (8 - s)));
}

// Reads n MFM bytes at bit position pos and merges the odd/even halves into n/2 data bytes.
void readOddEven(const uint8_t *bits, uint32_t pos, int nData, uint8_t *out) {
  for (int i = 0; i < nData; i++) {
    uint8_t odd = byteAt(bits, pos + 8u * i);
    uint8_t even = byteAt(bits, pos + 8u * (nData + i));
    out[i] = (uint8_t)(((odd << 1) & 0xAA) | (even & 0x55));
  }
}

}  // namespace

uint32_t checksum(const uint8_t *data, size_t len) {
  uint32_t c = 0;
  for (size_t i = 0; i + 4 <= len; i += 4) c ^= be32(data + i);
  return (c ^ (c >> 1)) & 0x55555555u;
}

bool encodeTrack(const uint8_t *trackData, int nsec, int trackNr, uint8_t *out, uint32_t cells) {
  const uint32_t nbytes = cells / 8;
  const uint32_t gap = (uint32_t)POST_INDEX_GAP_MFM_BYTES * (nsec / DD_SECTORS);
  if (cells % 8 || gap + (uint32_t)nsec * SECTOR_MFM_BYTES > nbytes) return false;
  memset(out, 0, nbytes);  // all-zero data = gap; clocks are filled in below (-> 0xAAAA)

  uint8_t *p = out + gap;
  for (int s = 0; s < nsec; s++) {
    const uint8_t *data = trackData + (size_t)s * SECTOR_BYTES;
    p += 4;  // two zero data words -> 0xAAAA 0xAAAA
    p[0] = 0x44; p[1] = 0x89; p[2] = 0x44; p[3] = 0x89;
    p += 4;
    uint8_t hdr[4 + 16] = {0xFF, (uint8_t)trackNr, (uint8_t)s, (uint8_t)(nsec - s)};  // + zero label
    splitOddEven(hdr, 4, p + INFO);
    splitOddEven(hdr + 4, 16, p + LABEL);
    uint8_t sum[4];
    putBe32(sum, checksum(hdr, sizeof hdr));
    splitOddEven(sum, 4, p + HSUM);
    putBe32(sum, checksum(data, SECTOR_BYTES));
    splitOddEven(sum, 4, p + DSUM);
    splitOddEven(data, SECTOR_BYTES, p + DATA);
    p += AFTER_SYNC_BYTES;
  }

  // Fill the clock bits: clock = 1 only between two 0 data bits. Bytes that already carry clock
  // bits (the 0x4489 syncs, which deliberately omit one) are left alone; 0x44 has none set but
  // fills to itself. The track is cyclic, so byte 0 follows the last byte's final data bit.
  uint8_t prev = out[nbytes - 1];
  for (uint32_t i = 0; i < nbytes; i++) {
    uint8_t x = out[i];
    if ((x & 0xAA) == 0) {
      uint16_t w = (uint16_t)((prev << 8) | x);
      w |= ~((w >> 1) | (w << 1)) & 0xAA;
      x = (uint8_t)w;
      out[i] = x;
    }
    prev = x;
  }
  return true;
}

uint32_t decodeTrack(const uint8_t *bits, uint32_t nbits, int nsec, int trackNr,
                     uint8_t *trackDataOut, int *badSectors) {
  uint32_t found = 0;
  int bad = 0;
  const uint32_t need = (uint32_t)AFTER_SYNC_BYTES * 8;
  uint32_t window = 0;
  uint8_t hdr[20], sumBuf[4], data[SECTOR_BYTES];

  for (uint32_t i = 0; i < nbits; i++) {
    window = (window << 1) | (uint32_t)getBit(bits, i);
    if (i < 31 || window != 0x44894489u) continue;
    const uint32_t pos = i + 1;  // first bit after the second sync
    if (pos + need > nbits) break;

    readOddEven(bits, pos + INFO * 8, 4, hdr);
    readOddEven(bits, pos + LABEL * 8, 16, hdr + 4);
    const int sec = hdr[2], togo = hdr[3];
    bool ok = hdr[0] == 0xFF && (trackNr < 0 || hdr[1] == (uint8_t)trackNr) && sec < nsec &&
              togo > 0 && togo <= nsec;
    if (ok) {
      readOddEven(bits, pos + HSUM * 8, 4, sumBuf);
      ok = be32(sumBuf) == checksum(hdr, sizeof hdr);
    }
    if (ok) {
      readOddEven(bits, pos + DSUM * 8, 4, sumBuf);
      readOddEven(bits, pos + DATA * 8, SECTOR_BYTES, data);
      ok = be32(sumBuf) == checksum(data, SECTOR_BYTES);
    }
    if (!ok) {
      bad++;
      continue;
    }
    memcpy(trackDataOut + (size_t)sec * SECTOR_BYTES, data, SECTOR_BYTES);
    found |= 1u << sec;
    i = pos + need - 1;  // skip the sector body
    window = 0;
  }
  if (badSectors) *badSectors = bad;
  return found;
}

bool isValidMfm(const uint8_t *bits, uint32_t nbits) {
  if (nbits < 2) return false;
  // Start just after a 1 so zero runs are measured correctly across the wrap.
  uint32_t start = 0;
  while (start < nbits && !getBit(bits, start)) start++;
  if (start == nbits) return false;
  int zeros = 0, prev = 1;
  for (uint32_t k = 1; k <= nbits; k++) {
    int b = getBit(bits, (start + k) % nbits);
    if (b) {
      if (prev) return false;
      zeros = 0;
    } else if (++zeros > 3) {
      return false;
    }
    prev = b;
  }
  return true;
}

void Pll::begin(float cellTicks, uint8_t *out, uint32_t capacityBits) {
  out_ = out;
  cap_ = capacityBits;
  nbits_ = 0;
  overflow_ = false;
  clock_ = centre_ = cellTicks;
  min_ = cellTicks * 0.9f;
  max_ = cellTicks * 1.1f;
  ticks_ = 0;
  if (out_ && cap_) memset(out_, 0, (cap_ + 7) / 8);
}

void Pll::put(int bit) {
  if (nbits_ >= cap_) {
    overflow_ = true;
    return;
  }
  if (bit) out_[nbits_ >> 3] |= (uint8_t)(0x80 >> (nbits_ & 7));
  nbits_++;
}

void Pll::flux(uint32_t t) {
  ticks_ += (float)t;
  if (ticks_ < clock_ / 2) return;

  // Clock out zero or more 0s followed by a 1.
  int zeros = 0;
  for (;;) {
    ticks_ -= clock_;
    if (ticks_ < clock_ / 2) break;
    zeros++;
    put(0);
  }
  put(1);

  // Phase: pull the window towards the transition. Period: follow the mismatch while in sync,
  // otherwise drift back towards the nominal clock.
  const float newTicks = ticks_ * (1.0f - 0.60f);
  if (zeros <= 3)
    clock_ += ticks_ * 0.05f;
  else
    clock_ += (centre_ - clock_) * 0.05f;
  if (clock_ < min_) clock_ = min_;
  if (clock_ > max_) clock_ = max_;
  ticks_ = newTicks;
}

}  // namespace amfm
