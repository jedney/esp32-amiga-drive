// GwFlux.h - Greaseweazle flux byte-stream codec and a read-stream generator.
// Plain C++17, no Arduino/ESP-IDF dependencies.
//
// Stream format (greaseweazle usb.py / firmware cdc_acm_protocol.h, Unlicense):
//   1..249            one interval of that many ticks
//   250..254, b2      250 + (b1-250)*255 + (b2-1)  (250..1524 ticks)
//   255, op, N28      op 1 = Index (ticks from the sample cursor to the index pulse; the cursor
//                     does not move), op 2 = Space (adds ticks with no transition),
//                     op 3 = Astable (write streams only)
//   0                 end of stream
// N28 = 28-bit value in 4 bytes, 7 bits each in bits 1..7, bit 0 always set. No byte inside a
// stream element is ever 0, so the first 0 byte is always the terminator.
// See docs/greaseweazle-protocol.md.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace gwflux {

enum Op : uint8_t { OP_INDEX = 1, OP_SPACE = 2, OP_ASTABLE = 3 };
constexpr uint32_t N28_MAX = (1u << 28) - 1;
constexpr size_t MAX_ELEMENT_BYTES = 7;  // Space + trailing interval byte

void putN28(uint8_t *out, uint32_t v);
uint32_t getN28(const uint8_t *in);

// Encodes one flux interval as the firmware does (1, 2 or 7 bytes; 0 ticks -> nothing).
// Returns the number of bytes written.
size_t putInterval(uint8_t *out, uint32_t ticks);
size_t putIndex(uint8_t *out, uint32_t ticksFromCursor);  // 6 bytes
size_t putSpace(uint8_t *out, uint32_t ticks);            // 6 bytes

// Parses a complete stream. Calls onFlux(ticks) for every transition (any Space time is added to
// the following interval, as usb.py does) and onIndex(ticksFromPreviousFlux) for every Index.
// Astable runs add no transitions. Stops at the first 0 byte.
// Returns the number of bytes consumed including the terminator, or 0 if the stream is truncated
// or contains an unknown opcode.
template <class FluxFn, class IndexFn>
size_t parse(const uint8_t *p, size_t n, FluxFn onFlux, IndexFn onIndex) {
  size_t i = 0;
  uint32_t pending = 0;  // Space ticks not yet attached to a transition
  while (i < n) {
    const uint8_t b = p[i];
    if (b == 0) return i + 1;
    if (b == 255) {
      if (i + 6 > n) return 0;
      const uint8_t op = p[i + 1];
      const uint32_t v = getN28(p + i + 2);
      if (op == OP_INDEX) onIndex(pending + v);
      else if (op == OP_SPACE) pending += v;
      else if (op != OP_ASTABLE) return 0;
      i += 6;
    } else if (b < 250) {
      onFlux(pending + b);
      pending = 0;
      i += 1;
    } else {
      if (i + 2 > n) return 0;
      onFlux(pending + 250u + (b - 250u) * 255u + (p[i + 1] - 1u));
      pending = 0;
      i += 2;
    }
  }
  return 0;
}

// Generates a ReadFlux stream from a cyclic MFM track, following the firmware's rules:
//  - time starts at a cell boundary (startBit); a 1 bit is a transition at the centre of its cell
//  - the index pulse is at the start of bit 0 of the track, once per revolution
//  - the read ends at `ticks` (if non-zero) or `linger` ticks after the `maxIndex`-th index (if
//    non-zero), whichever comes first; with both zero it never ends
//  - the stream is terminated with a 0 byte
// A track with no 1 bits produces Index ops only (an unformatted disk still has index pulses).
class Streamer {
public:
  struct Params {
    uint32_t ticks = 0;     // max read time (0 = no limit)
    uint32_t maxIndex = 0;  // index pulses to read before lingering (0 = no limit)
    uint32_t linger = 0;    // ticks to continue after maxIndex pulses
  };

  // bits/nbits: the track (cyclic). cellTicks: ticks per bitcell. jitterSeed != 0 adds a
  // pseudo-random -1/0/+1 tick to each transition.
  void begin(const uint8_t *bits, uint32_t nbits, uint32_t cellTicks, uint32_t startBit,
             const Params &p, uint32_t jitterSeed = 0);

  // Writes up to `cap` bytes (cap >= 8 makes progress). Returns the bytes written; the final
  // call includes the 0 terminator and sets done().
  size_t fill(uint8_t *out, size_t cap);

  bool done() const { return done_; }
  uint32_t indexCount() const { return indexCount_; }
  uint64_t revolutionTicks() const { return revTicks_; }
  uint64_t lastFluxTicks() const { return lastT_; }  // time of the last transition emitted

private:
  uint64_t nextTransition();

  const uint8_t *bits_ = nullptr;
  uint32_t nbits_ = 0, ct_ = 0, pos_ = 0, maxIndex_ = 0, linger_ = 0, indexCount_ = 0;
  uint32_t rng_ = 0;
  uint64_t cellT_ = 0, lastT_ = 0, nextIndexT_ = 0, revTicks_ = 0, deadline_ = 0, pendingT_ = 0;
  bool havePending_ = false, done_ = true, blank_ = false;
};

}  // namespace gwflux
