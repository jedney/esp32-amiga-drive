// EventLog.h - drive events for the log and the sound hook: types, line formatting,
// running counters and a fixed-size queue. Plain C++17, no ESP-IDF dependencies.
// See docs/DESIGN.md.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace evlog {

enum class Type : uint8_t {
  Select,       // a = unit
  Deselect,     // a = unit
  Motor,        // a = unit, b = on
  Seek,         // a = from cyl, b = to cyl, c = steps, d = step delay (us), e = duration (us)
  Head,         // a = head
  ReadFlux,     // a = cyl, b = head, c = revolutions x10, d = bytes, e = duration (us)
  WriteFlux,    // a = cyl, b = head, c = status (0 = ok), d = sectors decoded, e = sectors changed
  EraseFlux,    // a = cyl, b = head, d = ticks
  NoClickStep,  // a = 1 if it cleared Disk Change
  DskChg,       // a = 1 set / 0 clear
  Eject,        // a = disk (0-based), b = disk count; name = set
  Insert,       // a = disk, b = disk count, c = 1 failed, d = 1 write-protected, e = 1 HD;
                // name = set, detail = image path
  Button,       // a = 0 short, 1 long
  Reset,        // controller reset (host command)
  BusType,      // a = 0 none, 1 IBM-PC, 2 Shugart
  Watchdog,     // controller stopped motors after the idle timeout
  CommsReset,   // host "clear comms" (10000 baud); a = 1 for a USB bus reset
  Params,       // a = step delay (us), b = settle (ms), c = motor delay (ms), d = watchdog (ms)
  Load,         // image file read into RAM: a = KB, b = ms, c = 1 failed; detail = path
  Flush,        // changed sectors saved to the image file: a = sectors, b = ms, c = 1 failed;
                // detail = path
  Abandoned,    // the host stopped taking output / sending a write for the stall timeout:
                // a = 0 output (reply or stream), 1 WriteFlux data, 2 SinkBytes data
  TagIn,        // an RFID tag arrived on the reader: a = UID length (bytes), b = 1 simulated;
                // detail = UID (hex)
  TagOut,       // ... and left: a, b, detail as TagIn
  Count
};

struct Event {
  uint32_t ms = 0;  // time the operation started
  Type type = Type::Count;
  int32_t a = 0, b = 0, c = 0;
  uint32_t d = 0, e = 0;
  char name[24] = {};
  char detail[48] = {};
};

const char *typeName(Type t);

// "[evt] 12345 ms  SEEK 12->13" etc. Returns the length written (always NUL-terminated).
size_t format(const Event &e, char *out, size_t n);

// Running counters for sound design and diagnostics.
struct Stats {
  uint32_t events = 0;
  // head
  uint32_t seeks = 0, steps = 0, stepsIn = 0, stepsOut = 0, directionChanges = 0;
  int lastDirection = 0;          // +1 inward (higher cylinders), -1 outward
  uint32_t lastStepDelayUs = 0;   // step rate of the last seek
  uint64_t seekTimeUs = 0;
  int cylinder = 0, head = 0;
  // motor
  uint32_t motorStarts = 0;
  bool motorOn = false;
  uint32_t motorOnSinceMs = 0;
  uint64_t motorOnTotalMs = 0;    // completed spins only; see motorRunMs()
  // flux
  uint32_t reads = 0, writes = 0, erases = 0, sectorsWritten = 0, noClickSteps = 0;
  uint64_t readBytes = 0, readTimeUs = 0;
  // media and user
  uint32_t ejects = 0, inserts = 0, buttonPresses = 0, dskchgSets = 0, dskchgClears = 0;
  uint32_t tagsIn = 0, tagsOut = 0;
  // controller
  uint32_t watchdogs = 0, commsResets = 0, resets = 0, abandoned = 0;
  // storage (write-back cache)
  uint32_t loads = 0, flushes = 0, flushFailures = 0, flushedSectors = 0;
  uint32_t loadMsMax = 0, flushMsMax = 0;
  uint64_t flushMsTotal = 0;
  uint32_t stepDelayUs = 10000, settleMs = 15, motorDelayMs = 750, watchdogMs = 10000;  // SetParams

  void apply(const Event &e);
  uint64_t motorRunMs(uint32_t nowMs) const;  // includes the current spin
  uint32_t stepsPerSecond() const { return lastStepDelayUs ? 1000000u / lastStepDelayUs : 0; }
};

// Fixed-size FIFO of events. Not thread-safe: the caller locks.
template <size_t N>
class Queue {
public:
  bool push(const Event &e) {
    if (count_ == N) {
      dropped_++;
      return false;
    }
    buf_[(head_ + count_++) % N] = e;
    return true;
  }
  bool pop(Event &e) {
    if (!count_) return false;
    e = buf_[head_];
    head_ = (head_ + 1) % N;
    count_--;
    return true;
  }
  size_t size() const { return count_; }
  uint32_t takeDropped() {
    uint32_t d = dropped_;
    dropped_ = 0;
    return d;
  }

private:
  Event buf_[N];
  size_t head_ = 0, count_ = 0;
  uint32_t dropped_ = 0;
};

}  // namespace evlog
