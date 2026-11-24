// GwFlux.cpp - see GwFlux.h.
#include "GwFlux.h"

namespace gwflux {

namespace {
constexpr uint64_t NEVER = ~(uint64_t)0;
}

void putN28(uint8_t *out, uint32_t v) {
  out[0] = (uint8_t)(1 | (v << 1));
  out[1] = (uint8_t)(1 | (v >> 6));
  out[2] = (uint8_t)(1 | (v >> 13));
  out[3] = (uint8_t)(1 | (v >> 20));
}

uint32_t getN28(const uint8_t *in) {
  return ((uint32_t)(in[0] & 0xFE) >> 1) | ((uint32_t)(in[1] & 0xFE) << 6) |
         ((uint32_t)(in[2] & 0xFE) << 13) | ((uint32_t)(in[3] & 0xFE) << 20);
}

size_t putInterval(uint8_t *out, uint32_t t) {
  if (t == 0) return 0;
  if (t < 250) {
    out[0] = (uint8_t)t;
    return 1;
  }
  const uint32_t high = (t - 250) / 255;
  if (high < 5) {
    out[0] = (uint8_t)(250 + high);
    out[1] = (uint8_t)(1 + (t - 250) % 255);
    return 2;
  }
  out[0] = 255;
  out[1] = OP_SPACE;
  putN28(out + 2, t - 249);
  out[6] = 249;
  return 7;
}

size_t putIndex(uint8_t *out, uint32_t ticks) {
  out[0] = 255;
  out[1] = OP_INDEX;
  putN28(out + 2, ticks);
  return 6;
}

size_t putSpace(uint8_t *out, uint32_t ticks) {
  out[0] = 255;
  out[1] = OP_SPACE;
  putN28(out + 2, ticks);
  return 6;
}

void Streamer::begin(const uint8_t *bits, uint32_t nbits, uint32_t cellTicks, uint32_t startBit,
                     const Params &p, uint32_t jitterSeed) {
  bits_ = bits;
  nbits_ = nbits;
  ct_ = cellTicks;
  pos_ = nbits ? startBit % nbits : 0;
  maxIndex_ = p.maxIndex;
  linger_ = p.linger;
  indexCount_ = 0;
  rng_ = jitterSeed;
  cellT_ = 0;
  lastT_ = 0;
  revTicks_ = (uint64_t)nbits * cellTicks;
  nextIndexT_ = (uint64_t)((nbits - pos_) % (nbits ? nbits : 1)) * cellTicks;
  deadline_ = p.ticks ? p.ticks : NEVER;
  havePending_ = false;
  done_ = false;
  blank_ = true;
  for (uint32_t i = 0; i < (nbits + 7) / 8; i++)
    if (bits[i]) { blank_ = false; break; }
}

uint64_t Streamer::nextTransition() {
  if (blank_) return NEVER;
  for (;;) {
    const int bit = (bits_[pos_ >> 3] >> (7 - (pos_ & 7))) & 1;
    const uint64_t start = cellT_;
    cellT_ += ct_;
    if (++pos_ == nbits_) pos_ = 0;
    if (bit) {
      uint64_t t = start + ct_ / 2;
      if (rng_) {
        rng_ = rng_ * 1664525u + 1013904223u;
        t = t + ((rng_ >> 16) % 3) - 1;
      }
      return t;
    }
  }
}

size_t Streamer::fill(uint8_t *out, size_t cap) {
  size_t n = 0;
  while (!done_ && cap - n >= MAX_ELEMENT_BYTES + 1) {
    if (!havePending_) {
      pendingT_ = nextTransition();
      havePending_ = true;
    }
    if (revTicks_ && nextIndexT_ <= pendingT_ && nextIndexT_ <= deadline_) {
      n += putIndex(out + n, (uint32_t)(nextIndexT_ - lastT_));
      indexCount_++;
      if (maxIndex_ && indexCount_ >= maxIndex_) {
        const uint64_t d = nextIndexT_ + linger_;
        if (d < deadline_) deadline_ = d;
        maxIndex_ = 0;  // now just a linger deadline, as the firmware does
      }
      nextIndexT_ += revTicks_;
      continue;
    }
    if (pendingT_ > deadline_) {
      out[n++] = 0;
      done_ = true;
      break;
    }
    n += putInterval(out + n, (uint32_t)(pendingT_ - lastT_));
    lastT_ = pendingT_;
    havePending_ = false;
  }
  return n;
}

}  // namespace gwflux
