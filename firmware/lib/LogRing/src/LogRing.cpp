// LogRing.cpp - see LogRing.h.
//
// Each entry is HEADER bytes (seq u32, ms u32, src u8, level u8, text length u16, little-endian)
// followed by the text, stored byte by byte around the end of the buffer.
#include "LogRing.h"

#include <string.h>

namespace logring {

const char *srcName(Src s) {
  switch (s) {
    case Src::Console: return "console";
    case Src::Evt: return "evt";
    case Src::Sys: return "sys";
    case Src::Web: return "web";
  }
  return "?";
}

Ring::Ring(void *mem, size_t bytes, size_t maxLine)
    : buf_(static_cast<uint8_t *>(mem)), cap_(mem ? bytes : 0), maxLine_(maxLine) {
  if (cap_ > HEADER && maxLine_ > cap_ - HEADER) maxLine_ = cap_ - HEADER;
  if (maxLine_ > 0xFFFF) maxLine_ = 0xFFFF;
  if (cap_ <= HEADER) maxLine_ = 0;
  scratch_.resize(maxLine_ + 1);
}

void Ring::put(size_t at, const void *src, size_t n) {
  const uint8_t *s = static_cast<const uint8_t *>(src);
  at %= cap_;
  const size_t first = n < cap_ - at ? n : cap_ - at;
  memcpy(buf_ + at, s, first);
  memcpy(buf_, s + first, n - first);
}

void Ring::get(size_t at, void *dst, size_t n) const {
  uint8_t *d = static_cast<uint8_t *>(dst);
  at %= cap_;
  const size_t first = n < cap_ - at ? n : cap_ - at;
  memcpy(d, buf_ + at, first);
  memcpy(d + first, buf_, n - first);
}

void Ring::dropOldest() {
  uint8_t h[HEADER];
  get(head_, h, HEADER);
  const size_t size = HEADER + (h[10] | h[11] << 8);
  head_ = (head_ + size) % cap_;
  used_ -= size;
  count_--;
  first_++;
}

uint32_t Ring::append(uint32_t ms, Src src, char level, const char *text, size_t len) {
  if (!cap_) return 0;
  while (len && (text[len - 1] == '\n' || text[len - 1] == '\r')) len--;
  if (len > maxLine_) len = maxLine_;
  const size_t size = HEADER + len;
  while (count_ && cap_ - used_ < size) dropOldest();

  const uint32_t seq = next_++;
  uint8_t h[HEADER] = {(uint8_t)seq,        (uint8_t)(seq >> 8), (uint8_t)(seq >> 16), (uint8_t)(seq >> 24),
                       (uint8_t)ms,         (uint8_t)(ms >> 8),  (uint8_t)(ms >> 16),  (uint8_t)(ms >> 24),
                       (uint8_t)src,        (uint8_t)level,      (uint8_t)len,         (uint8_t)(len >> 8)};
  const size_t tail = (head_ + used_) % cap_;
  put(tail, h, HEADER);
  put(tail + HEADER, text, len);
  used_ += size;
  if (!count_++) first_ = seq;
  return seq;
}

ReadResult Ring::read(uint32_t sinceSeq, size_t maxBytes, const std::function<void(const Line &)> &cb) const {
  ReadResult r;
  r.lastSeq = sinceSeq;
  if (!count_) {
    r.gap = sinceSeq + 1 < first_ && sinceSeq < lastSeq();
    return r;
  }
  r.gap = sinceSeq + 1 < first_;
  size_t at = head_, bytes = 0;
  for (size_t i = 0; i < count_; i++) {
    uint8_t h[HEADER];
    get(at, h, HEADER);
    Line l;
    l.seq = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
    l.len = h[10] | h[11] << 8;
    if (l.seq > sinceSeq) {
      if (r.lines && bytes >= maxBytes) break;
      l.ms = (uint32_t)h[4] | (uint32_t)h[5] << 8 | (uint32_t)h[6] << 16 | (uint32_t)h[7] << 24;
      l.src = static_cast<Src>(h[8]);
      l.level = (char)h[9];
      get(at + HEADER, scratch_.data(), l.len);
      scratch_[l.len] = 0;
      l.text = scratch_.data();
      cb(l);
      bytes += l.len;
      r.lines++;
      r.lastSeq = l.seq;
    }
    at = (at + HEADER + l.len) % cap_;
  }
  return r;
}

}  // namespace logring
