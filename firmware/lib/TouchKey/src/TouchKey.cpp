// TouchKey.cpp - see TouchKey.h.
#include "TouchKey.h"

namespace touchkey {

void Key::setThreshold(int32_t counts) {
  threshold_ = counts > 0 ? counts : 0;
  if (!threshold_) touched_ = false;
}

void Key::lockout(uint32_t untilMs) {
  // A later lockout never shortens an earlier one.
  if (!haveLock_ || (int32_t)(untilMs - lockUntil_) > 0) lockUntil_ = untilMs;
  haveLock_ = true;
  if (touched_) locked_ = true;
}

Event Key::update(uint32_t nowMs, int32_t delta) {
  if (haveLock_ && (int32_t)(nowMs - lockUntil_) >= 0) haveLock_ = false;  // over (and wrap-safe)
  if (!threshold_) {
    touched_ = false;
    return Event::None;
  }
  if (!touched_) {
    if (delta < threshold_) return Event::None;
    touched_ = true;
    since_ = nowMs;
    locked_ = haveLock_;
    held_ = stuck_ = reported_ = false;
    return Event::None;
  }
  const uint32_t ms = nowMs - since_;
  const bool released = delta < releaseLevel();
  if (released) touched_ = false;
  if (locked_) {
    if (!reported_ && ms >= tapMinMs_) {
      reported_ = true;
      return Event::Ignored;
    }
  } else if (!held_ && ms >= holdMs_) {
    held_ = true;
    return Event::Hold;
  } else if (released && !held_ && ms >= tapMinMs_) {
    return Event::Tap;
  }
  if (!released && !stuck_ && ms >= stuckMs_) {
    stuck_ = true;
    return Event::Stuck;
  }
  return Event::None;
}

const char *gradeName(Grade g) {
  switch (g) {
    case Grade::Good: return "good";
    case Grade::Weak: return "weak";
    case Grade::Unsteady: return "unsteady";
    default: return "too_weak";
  }
}

// Swapped away, not cleared: the buffers (about 1 KB each) are in internal RAM on the drive.
void Calibration::reset() {
  std::vector<int32_t>().swap(idle_);
  std::vector<int32_t>().swap(touch_);
}

Result Calibration::result() const {
  Result r;
  if (idle_.empty() || touch_.empty()) return r;
  struct Stats {
    int32_t mean, min, max;
  };
  const auto stats = [](const std::vector<int32_t> &v) {
    Stats s{0, v[0], v[0]};
    int64_t sum = 0;
    for (int32_t x : v) {
      sum += x;
      if (x < s.min) s.min = x;
      if (x > s.max) s.max = x;
    }
    s.mean = (int32_t)(sum / (int64_t)v.size());
    return s;
  };
  const Stats i = stats(idle_), t = stats(touch_);
  r.idleMean = i.mean;
  r.idleNoise = i.max - i.min;
  r.touchMean = t.mean;
  r.signal = t.mean - i.mean;
  const int32_t noise = r.idleNoise > 1 ? r.idleNoise : 1;
  const int32_t q = r.signal > 0 ? r.signal / noise : 0;
  r.quality = q > 999 ? 999 : q;

  const int32_t spread = t.max - t.min;
  // A finger that was there for part of the time: the readings reached well above the noise,
  // but spread over more than half of what they averaged.
  const bool reached = (int64_t)(t.max - i.mean) >= 4LL * noise;
  if (reached && (int64_t)spread * 2 > r.signal) {
    r.grade = Grade::Unsteady;
  } else if (r.signal <= 0 || r.signal < 4LL * noise) {
    r.grade = Grade::TooWeak;
  } else {
    r.grade = r.signal >= 8LL * noise ? Grade::Good : Grade::Weak;
  }
  if (r.usable()) {
    int64_t th = r.idleMean + (int64_t)r.signal * 2 / 5;
    if (th < 1) th = 1;
    if (th > MAX_THRESHOLD) th = MAX_THRESHOLD;
    r.threshold = (int32_t)th;
  }
  return r;
}

}  // namespace touchkey
