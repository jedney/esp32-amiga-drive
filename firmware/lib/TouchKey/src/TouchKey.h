// TouchKey.h - the touch logo's logic: readings in, taps and holds out, and the calibration
// maths. Plain C++17, no ESP-IDF: main/touch_logo.* feeds it the sensor.
//
// A reading ("delta") is the sensor's filtered value minus its baseline, in raw counts, with a
// touch positive. A touch starts when delta reaches the threshold and ends when it falls below
// the release level (70 % of the threshold), so a reading that wavers around the threshold is
// one touch.
//   Tap    released after at least tapMinMs and before holdMs
//   Hold   still touched at holdMs (once per touch)
//   Stuck  still touched at stuckMs: nothing more until it is released
// A lockout swallows the touch in progress and any that starts before it ends, even if the
// finger stays on after that; Ignored reports such a touch once, when it has lasted tapMinMs.
// Threshold 0 = not calibrated: no events at all.
#pragma once
#include <stdint.h>

#include <vector>

namespace touchkey {

enum class Event : uint8_t { None, Tap, Hold, Stuck, Ignored };

constexpr uint32_t DEFAULT_TAP_MIN_MS = 80;
constexpr uint32_t DEFAULT_HOLD_MS = 1500;
constexpr uint32_t DEFAULT_STUCK_MS = 10000;
constexpr int32_t RELEASE_PERCENT = 70;

class Key {
public:
  // threshold 0 = not calibrated.
  void setThreshold(int32_t counts);
  int32_t threshold() const { return threshold_; }
  int32_t releaseLevel() const { return (int32_t)((int64_t)threshold_ * RELEASE_PERCENT / 100); }
  void setTapMinMs(uint32_t ms) { tapMinMs_ = ms; }
  void setHoldMs(uint32_t ms) { holdMs_ = ms; }
  void setStuckMs(uint32_t ms) { stuckMs_ = ms; }

  // One reading. At most one event per call.
  Event update(uint32_t nowMs, int32_t delta);
  // Ignore the touch in progress and every touch that starts before untilMs.
  void lockout(uint32_t untilMs);

  bool touched() const { return touched_; }

private:
  int32_t threshold_ = 0;
  uint32_t tapMinMs_ = DEFAULT_TAP_MIN_MS, holdMs_ = DEFAULT_HOLD_MS, stuckMs_ = DEFAULT_STUCK_MS;
  uint32_t since_ = 0, lockUntil_ = 0;
  bool haveLock_ = false;
  bool touched_ = false, locked_ = false, held_ = false, stuck_ = false, reported_ = false;
};

// ------------------------------------------------------------------ calibration
// Feed idle() while nothing touches the logo, then touch() with a finger held on it.
//   signal    = touchMean - idleMean
//   quality   = signal / max(idleNoise, 1)     idleNoise is peak-to-peak
//   threshold = idleMean + 0.4 * signal
// Good: quality >= 8. Weak: 4 to 8 (usable). TooWeak: below 4. Unsteady: the touch readings
// spread over more than half the signal (the finger moved or was lifted part-way).
enum class Grade : uint8_t { Good, Weak, TooWeak, Unsteady };
const char *gradeName(Grade g);  // "good", "weak", "too_weak", "unsteady"

constexpr int32_t MAX_THRESHOLD = 65535;

struct Result {
  Grade grade = Grade::TooWeak;
  int32_t idleMean = 0, idleNoise = 0, touchMean = 0, signal = 0;
  int32_t quality = 0;    // rounded down, 0..999
  int32_t threshold = 0;  // 1..MAX_THRESHOLD; 0 when it can't be used
  bool usable() const { return grade == Grade::Good || grade == Grade::Weak; }
};

class Calibration {
public:
  void reset();
  void resetTouch() { touch_.clear(); }
  void idle(int32_t delta) { idle_.push_back(delta); }
  void touch(int32_t delta) { touch_.push_back(delta); }
  size_t idleCount() const { return idle_.size(); }
  size_t touchCount() const { return touch_.size(); }
  Result result() const;

private:
  std::vector<int32_t> idle_, touch_;
};

}  // namespace touchkey
