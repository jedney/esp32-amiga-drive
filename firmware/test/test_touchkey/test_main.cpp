// Host unit tests for lib/TouchKey: tap and hold timing at the boundaries, hysteresis,
// lockout, stuck, uncalibrated, and the calibration maths and grades.
// Run:  pio test -e native
#include <unity.h>

#include <vector>

#include "TouchKey.h"

using namespace touchkey;

void setUp() {}
void tearDown() {}

namespace {

constexpr int32_t TH = 200, ON = 500, OFF = 0;

struct Rig {
  Key k;
  uint32_t now = 1000;
  std::vector<Event> all;
  Rig(int32_t th = TH) { k.setThreshold(th); }
  Event at(uint32_t ms, int32_t delta) {
    now = ms;
    const Event e = k.update(ms, delta);
    if (e != Event::None) all.push_back(e);
    return e;
  }
  // Touched for `ms` from now, sampled every 20 ms (and at the end), then released.
  void touch(uint32_t ms) {
    const uint32_t t0 = now += 20;
    for (uint32_t t = 0; t < ms; t += 20) at(t0 + t, ON);
    at(t0 + ms, OFF);
  }
};

void expect(const Rig &r, std::vector<Event> want) {
  TEST_ASSERT_EQUAL_UINT32(want.size(), r.all.size());
  for (size_t i = 0; i < want.size(); i++) TEST_ASSERT_EQUAL_INT((int)want[i], (int)r.all[i]);
}

}  // namespace

void test_tap_boundaries() {
  Rig a;
  a.touch(79);
  expect(a, {});
  Rig b;
  b.touch(80);
  expect(b, {Event::Tap});
  Rig c;
  c.at(100, ON);
  c.at(1599, OFF);  // 1499 ms
  expect(c, {Event::Tap});
}

void test_hold_boundaries() {
  Rig r;
  r.at(100, ON);
  TEST_ASSERT_EQUAL_INT((int)Event::None, (int)r.at(1599, ON));
  TEST_ASSERT_EQUAL_INT((int)Event::Hold, (int)r.at(1600, ON));  // 1500 ms
  r.at(2000, ON);
  r.at(2500, OFF);
  expect(r, {Event::Hold});  // once, and no tap on release
  Rig s;                     // released between two readings, at exactly 1500 ms
  s.at(100, ON);
  s.at(1600, OFF);
  expect(s, {Event::Hold});
}

void test_tap_min_setting() {
  Rig r;
  r.k.setTapMinMs(200);
  r.touch(199);
  expect(r, {});
  r.touch(200);
  expect(r, {Event::Tap});
}

void test_hysteresis_gives_one_event() {
  Rig r;
  TEST_ASSERT_EQUAL_INT(140, r.k.releaseLevel());
  r.at(100, 199);  // below the threshold: no touch
  TEST_ASSERT_FALSE(r.k.touched());
  r.at(120, 200);
  TEST_ASSERT_TRUE(r.k.touched());
  // Wavering around the threshold, never below the release level.
  for (int i = 0; i < 20; i++) r.at(140 + i * 20, i % 2 ? 210 : 150);
  r.at(600, 140);
  TEST_ASSERT_TRUE(r.k.touched());
  r.at(620, 139);
  TEST_ASSERT_FALSE(r.k.touched());
  expect(r, {Event::Tap});
}

void test_lockout() {
  Rig r;
  r.k.lockout(3000);
  r.at(2000, ON);
  r.at(2020, ON);
  TEST_ASSERT_EQUAL_INT((int)Event::Ignored, (int)r.at(2100, ON));
  r.at(2500, OFF);
  expect(r, {Event::Ignored});  // reported once, no tap
  r.all.clear();
  r.at(3000, ON);  // the lockout is over
  r.at(3200, OFF);
  expect(r, {Event::Tap});
}

void test_lockout_touch_spanning_its_end() {
  Rig r;
  r.k.lockout(3000);
  r.at(2900, ON);
  for (uint32_t t = 2920; t <= 5000; t += 20) r.at(t, ON);  // held well past the end
  r.at(5020, OFF);
  expect(r, {Event::Ignored});  // neither Hold nor Tap
}

void test_lockout_cancels_the_touch_in_progress() {
  Rig r;
  r.at(1000, ON);
  r.at(1040, ON);
  r.k.lockout(3040);
  r.at(1200, ON);
  r.at(1300, OFF);
  expect(r, {Event::Ignored});
}

void test_brush_during_lockout_is_silent() {
  Rig r;
  r.k.lockout(3000);
  r.touch(40);
  expect(r, {});
}

void test_lockout_across_millis_wrap() {
  Rig r;
  r.k.lockout(0xFFFFFF00u + 2000);  // wraps
  r.at(0xFFFFFF10u, ON);
  r.at(0xFFFFFFF0u, OFF);
  expect(r, {Event::Ignored});
  r.all.clear();
  r.at(3000, ON);
  r.at(3200, OFF);
  expect(r, {Event::Tap});
}

void test_stuck_then_release_then_normal() {
  Rig r;
  r.at(1000, ON);
  for (uint32_t t = 1020; t < 11000; t += 20) r.at(t, ON);
  expect(r, {Event::Hold});
  TEST_ASSERT_EQUAL_INT((int)Event::Stuck, (int)r.at(11000, ON));
  for (uint32_t t = 11020; t < 30000; t += 20) r.at(t, ON);
  r.at(30000, OFF);
  expect(r, {Event::Hold, Event::Stuck});
  r.all.clear();
  r.now = 31000;
  r.touch(200);
  expect(r, {Event::Tap});
}

void test_uncalibrated_gives_nothing() {
  Rig r(0);
  r.touch(200);
  r.touch(2000);
  r.touch(12000);
  expect(r, {});
  TEST_ASSERT_FALSE(r.k.touched());
}

// ------------------------------------------------------------------ calibration
namespace {
// `n` readings alternating mean - pp/2 and mean + pp/2.
void feed(Calibration &c, bool touch, int32_t mean, int32_t pp, int n = 150) {
  for (int i = 0; i < n; i++) {
    const int32_t v = i % 2 ? mean + pp / 2 : mean - pp / 2;
    touch ? c.touch(v) : c.idle(v);
  }
}
Result run(int32_t idleNoise, int32_t signal, int32_t touchNoise = 0) {
  Calibration c;
  feed(c, false, 0, idleNoise);
  feed(c, true, signal, touchNoise);
  return c.result();
}
}  // namespace

void test_calibration_good() {
  const Result r = run(10, 400, 10);
  TEST_ASSERT_EQUAL_INT((int)Grade::Good, (int)r.grade);
  TEST_ASSERT_EQUAL_INT(0, r.idleMean);
  TEST_ASSERT_EQUAL_INT(10, r.idleNoise);
  TEST_ASSERT_EQUAL_INT(400, r.signal);
  TEST_ASSERT_EQUAL_INT(40, r.quality);
  TEST_ASSERT_EQUAL_INT(160, r.threshold);
  TEST_ASSERT_TRUE(r.usable());
}

void test_calibration_grades_at_the_boundaries() {
  TEST_ASSERT_EQUAL_INT((int)Grade::Good, (int)run(10, 80).grade);
  TEST_ASSERT_EQUAL_INT((int)Grade::Weak, (int)run(10, 79).grade);
  TEST_ASSERT_EQUAL_INT((int)Grade::Weak, (int)run(10, 40).grade);
  TEST_ASSERT_EQUAL_INT((int)Grade::TooWeak, (int)run(10, 39).grade);
  const Result weak = run(10, 25, 10);
  TEST_ASSERT_EQUAL_INT((int)Grade::TooWeak, (int)weak.grade);
  TEST_ASSERT_EQUAL_INT(2, weak.quality);
  TEST_ASSERT_EQUAL_INT(0, weak.threshold);
  TEST_ASSERT_FALSE(weak.usable());
}

void test_calibration_no_touch_is_too_weak() {
  TEST_ASSERT_EQUAL_INT((int)Grade::TooWeak, (int)run(10, 0, 10).grade);
  TEST_ASSERT_EQUAL_INT((int)Grade::TooWeak, (int)run(10, -300).grade);
  Calibration empty;
  TEST_ASSERT_EQUAL_INT((int)Grade::TooWeak, (int)empty.result().grade);
}

void test_calibration_unsteady() {
  Calibration c;
  feed(c, false, 0, 10);
  feed(c, true, 400, 10, 75);  // the finger lifted half-way
  feed(c, true, 0, 10, 75);
  const Result r = c.result();
  TEST_ASSERT_EQUAL_INT((int)Grade::Unsteady, (int)r.grade);
  TEST_ASSERT_FALSE(r.usable());
  // Spread of exactly half the signal is still steady.
  TEST_ASSERT_EQUAL_INT((int)Grade::Good, (int)run(10, 400, 200).grade);
  TEST_ASSERT_EQUAL_INT((int)Grade::Unsteady, (int)run(10, 400, 202).grade);
}

void test_calibration_offset_and_limits() {
  Calibration c;
  feed(c, false, 100, 0);
  feed(c, true, 600, 0);
  Result r = c.result();
  TEST_ASSERT_EQUAL_INT(500, r.signal);
  TEST_ASSERT_EQUAL_INT(300, r.threshold);  // idle mean + 40 % of the signal
  TEST_ASSERT_EQUAL_INT(500, r.quality);    // noise 0 counts as 1
  r = run(1, 500000);
  TEST_ASSERT_EQUAL_INT(999, r.quality);
  TEST_ASSERT_EQUAL_INT(MAX_THRESHOLD, r.threshold);
  c.reset();
  TEST_ASSERT_EQUAL_UINT32(0, c.idleCount() + c.touchCount());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_tap_boundaries);
  RUN_TEST(test_hold_boundaries);
  RUN_TEST(test_tap_min_setting);
  RUN_TEST(test_hysteresis_gives_one_event);
  RUN_TEST(test_lockout);
  RUN_TEST(test_lockout_touch_spanning_its_end);
  RUN_TEST(test_lockout_cancels_the_touch_in_progress);
  RUN_TEST(test_brush_during_lockout_is_silent);
  RUN_TEST(test_lockout_across_millis_wrap);
  RUN_TEST(test_stuck_then_release_then_normal);
  RUN_TEST(test_uncalibrated_gives_nothing);
  RUN_TEST(test_calibration_good);
  RUN_TEST(test_calibration_grades_at_the_boundaries);
  RUN_TEST(test_calibration_no_touch_is_too_weak);
  RUN_TEST(test_calibration_unsteady);
  RUN_TEST(test_calibration_offset_and_limits);
  return UNITY_END();
}
