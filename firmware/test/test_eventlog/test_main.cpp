// Host unit tests for lib/EventLog: line formats, counters and the event queue.
// Run:  pio test -e native
#include <unity.h>

#include <string.h>

#include <string>

#include "EventLog.h"

using namespace evlog;

void setUp() {}
void tearDown() {}

static Event ev(Type t, uint32_t ms, int32_t a = 0, int32_t b = 0, int32_t c = 0, uint32_t d = 0,
                uint32_t e = 0, const char *name = "", const char *detail = "") {
  Event x;
  x.type = t;
  x.ms = ms;
  x.a = a; x.b = b; x.c = c; x.d = d; x.e = e;
  strncpy(x.name, name, sizeof x.name - 1);
  strncpy(x.detail, detail, sizeof x.detail - 1);
  return x;
}

static std::string fmt(const Event &e) {
  char b[160];
  format(e, b, sizeof b);
  return b;
}

#define LINE(expected, e) TEST_ASSERT_EQUAL_STRING(expected, fmt(e).c_str())

void test_tag_events() {
  LINE("[evt]      100 ms  TAG IN E992B029 (4 bytes)", ev(Type::TagIn, 100, 4, 0, 0, 0, 0, "", "E992B029"));
  LINE("[evt]      200 ms  TAG OUT 04A1B2C3D4E580 (7 bytes) simulated", ev(Type::TagOut, 200, 7, 1, 0, 0, 0, "", "04A1B2C3D4E580"));
  TEST_ASSERT_EQUAL_STRING("TAG IN", typeName(Type::TagIn));
  TEST_ASSERT_EQUAL_STRING("TAG OUT", typeName(Type::TagOut));
  Stats s;
  s.apply(ev(Type::TagIn, 1, 4));
  s.apply(ev(Type::TagOut, 2, 4));
  s.apply(ev(Type::TagIn, 3, 7));
  TEST_ASSERT_EQUAL_UINT32(2, s.tagsIn);
  TEST_ASSERT_EQUAL_UINT32(1, s.tagsOut);
}

void test_line_formats() {
  LINE("[evt]    12345 ms  SELECT 0", ev(Type::Select, 12345, 0));
  LINE("[evt]    12345 ms  MOTOR on", ev(Type::Motor, 12345, 0, 1));
  LINE("[evt]    12345 ms  MOTOR off", ev(Type::Motor, 12345, 0, 0));
  LINE("[evt]    12345 ms  SEEK 12->13", ev(Type::Seek, 12345, 12, 13, 1));
  LINE("[evt]    12345 ms  SEEK 0->79 (79 steps, 3.0 ms/step)", ev(Type::Seek, 12345, 0, 79, 79, 3000, 237000));
  LINE("[evt]    12345 ms  SEEK 40->39 (1 step, 3.0 ms/step)", ev(Type::Seek, 12345, 40, 39, 1, 3000));
  LINE("[evt]    12345 ms  HEAD 1", ev(Type::Head, 12345, 1));
  LINE("[evt]    12345 ms  READFLUX c12 h1 2.0 revs 96KB 61ms", ev(Type::ReadFlux, 12345, 12, 1, 20, 96 * 1024, 61000));
  LINE("[evt]    12345 ms  WRITEFLUX c40 h0 changed sectors 3,4", ev(Type::WriteFlux, 12345, 40, 0, 0, 0x7FF, 0x18));
  LINE("[evt]    12345 ms  WRITEFLUX c40 h0 changed sectors none", ev(Type::WriteFlux, 12345, 40, 0, 0, 0x7FF, 0));
  LINE("[evt]    12345 ms  WRITEFLUX c40 h0 changed sectors none (no AmigaDOS sectors decoded)",
       ev(Type::WriteFlux, 12345, 40, 0, 0, 0, 0));
  LINE("[evt]    12345 ms  WRITEFLUX c40 h0 status 13 changed sectors 0", ev(Type::WriteFlux, 12345, 40, 0, 13, 1, 1));
  LINE("[evt]    12345 ms  DSKCHG set", ev(Type::DskChg, 12345, 1));
  LINE("[evt]    12345 ms  DSKCHG clear", ev(Type::DskChg, 12345, 0));
  LINE("[evt]    12345 ms  NOCLICKSTEP", ev(Type::NoClickStep, 12345, 1));
  LINE("[evt]    12345 ms  EJECT gamea 2/4", ev(Type::Eject, 12345, 1, 4, 0, 0, 0, "gamea"));
  LINE("[evt]    12345 ms  INSERT gamea 3/4  builtin:test_c.adf (write-protected)",
       ev(Type::Insert, 12345, 2, 4, 0, 1, 0, "gamea", "builtin:test_c.adf"));
  LINE("[evt]    12345 ms  INSERT savetest 1/1  /images/test_b.adf",
       ev(Type::Insert, 12345, 0, 1, 0, 0, 0, "savetest", "/images/test_b.adf"));
  LINE("[evt]    12345 ms  INSERT x 1/1 FAILED - drive stays empty", ev(Type::Insert, 12345, 0, 1, 1, 0, 0, "x"));
  LINE("[evt]    12345 ms  BUTTON", ev(Type::Button, 12345, 0));
  LINE("[evt]    12345 ms  BUTTON long", ev(Type::Button, 12345, 1));
  LINE("[evt]    12345 ms  BUS IBM-PC", ev(Type::BusType, 12345, 1));
}

void test_storage_events() {
  LINE("[evt]    12345 ms  LOAD /images/test_b.adf 880 KB 412 ms",
       ev(Type::Load, 12345, 880, 412, 0, 0, 0, "", "/images/test_b.adf"));
  LINE("[evt]    12345 ms  LOAD /images/x.adf FAILED", ev(Type::Load, 12345, 0, 3, 1, 0, 0, "", "/images/x.adf"));
  LINE("[evt]    12345 ms  FLUSH /images/test_b.adf 3 sectors 2840 ms",
       ev(Type::Flush, 12345, 3, 2840, 0, 0, 0, "", "/images/test_b.adf"));
  LINE("[evt]    12345 ms  FLUSH /images/test_b.adf 1 sector 9 ms FAILED - will retry",
       ev(Type::Flush, 12345, 1, 9, 1, 0, 0, "", "/images/test_b.adf"));

  Stats s;
  s.apply(ev(Type::Load, 1, 880, 400));
  s.apply(ev(Type::Load, 2, 0, 5, 1));  // failed: not counted
  s.apply(ev(Type::Flush, 3, 3, 2000));
  s.apply(ev(Type::Flush, 4, 1, 3000));
  s.apply(ev(Type::Flush, 5, 1, 10, 1));
  TEST_ASSERT_EQUAL_UINT32(1, s.loads);
  TEST_ASSERT_EQUAL_UINT32(400, s.loadMsMax);
  TEST_ASSERT_EQUAL_UINT32(2, s.flushes);
  TEST_ASSERT_EQUAL_UINT32(4, s.flushedSectors);
  TEST_ASSERT_EQUAL_UINT32(3000, s.flushMsMax);
  TEST_ASSERT_EQUAL_UINT32(5000, (uint32_t)s.flushMsTotal);
  TEST_ASSERT_EQUAL_UINT32(1, s.flushFailures);
}

void test_format_truncates_safely() {
  char b[20];
  size_t n = format(ev(Type::ReadFlux, 1, 1, 1, 13, 50000, 61000), b, sizeof b);
  TEST_ASSERT_EQUAL_UINT32(strlen(b), n);
  TEST_ASSERT_TRUE(n < sizeof b);
  TEST_ASSERT_EQUAL_UINT32(0, format(ev(Type::Head, 1), b, 0));
}

void test_stats_head_and_direction() {
  Stats s;
  s.apply(ev(Type::Seek, 100, 0, 10, 10, 3000, 30000));
  s.apply(ev(Type::Seek, 200, 10, 12, 2, 3000, 6000));   // same direction
  s.apply(ev(Type::Seek, 300, 12, 5, 7, 5000, 35000));   // reverses
  s.apply(ev(Type::Seek, 400, 5, 5, 0, 5000, 0));        // no movement: direction kept
  s.apply(ev(Type::Seek, 500, 5, 6, 1, 5000, 5000));     // reverses again
  TEST_ASSERT_EQUAL_UINT32(5, s.seeks);
  TEST_ASSERT_EQUAL_UINT32(20, s.steps);
  TEST_ASSERT_EQUAL_UINT32(13, s.stepsIn);
  TEST_ASSERT_EQUAL_UINT32(7, s.stepsOut);
  TEST_ASSERT_EQUAL_UINT32(2, s.directionChanges);
  TEST_ASSERT_EQUAL_INT(6, s.cylinder);
  TEST_ASSERT_EQUAL_UINT32(200, s.stepsPerSecond());  // 5 ms/step
  TEST_ASSERT_EQUAL_UINT64(76000, s.seekTimeUs);
}

void test_stats_motor_run_time() {
  Stats s;
  s.apply(ev(Type::Motor, 1000, 0, 1));
  s.apply(ev(Type::Motor, 1500, 0, 1));  // already on: not a new start
  TEST_ASSERT_EQUAL_UINT64(2000, s.motorRunMs(3000));
  s.apply(ev(Type::Motor, 4000, 0, 0));
  s.apply(ev(Type::Motor, 4500, 0, 0));  // already off
  TEST_ASSERT_EQUAL_UINT64(3000, s.motorRunMs(9000));
  s.apply(ev(Type::Motor, 10000, 0, 1));
  TEST_ASSERT_EQUAL_UINT64(3500, s.motorRunMs(10500));
  TEST_ASSERT_EQUAL_UINT32(2, s.motorStarts);
}

void test_stats_params_flux_and_media() {
  Stats s;
  s.apply(ev(Type::Params, 0, 3000, 15, 10, 10000));
  TEST_ASSERT_EQUAL_UINT32(3000, s.stepDelayUs);
  TEST_ASSERT_EQUAL_UINT32(10, s.motorDelayMs);
  s.apply(ev(Type::ReadFlux, 0, 1, 0, 13, 50000, 60000));
  s.apply(ev(Type::WriteFlux, 0, 40, 0, 0, 0x7FF, 0x9));
  s.apply(ev(Type::Insert, 0, 0, 1, 1));  // failed: not counted
  s.apply(ev(Type::Insert, 0, 0, 1, 0));
  s.apply(ev(Type::Eject, 0, 0, 1));
  s.apply(ev(Type::DskChg, 0, 1));
  s.apply(ev(Type::DskChg, 0, 0));
  TEST_ASSERT_EQUAL_UINT32(1, s.reads);
  TEST_ASSERT_EQUAL_UINT64(50000, s.readBytes);
  TEST_ASSERT_EQUAL_UINT32(2, s.sectorsWritten);
  TEST_ASSERT_EQUAL_UINT32(1, s.inserts);
  TEST_ASSERT_EQUAL_UINT32(1, s.ejects);
  TEST_ASSERT_EQUAL_UINT32(1, s.dskchgSets);
  TEST_ASSERT_EQUAL_UINT32(1, s.dskchgClears);
}

void test_queue_order_and_overflow() {
  Queue<4> q;
  for (int i = 0; i < 6; i++) q.push(ev(Type::Head, (uint32_t)i));
  TEST_ASSERT_EQUAL_UINT32(4, q.size());
  TEST_ASSERT_EQUAL_UINT32(2, q.takeDropped());
  TEST_ASSERT_EQUAL_UINT32(0, q.takeDropped());
  Event e;
  for (uint32_t i = 0; i < 4; i++) {
    TEST_ASSERT_TRUE(q.pop(e));
    TEST_ASSERT_EQUAL_UINT32(i, e.ms);  // oldest first; the newest were dropped
  }
  TEST_ASSERT_FALSE(q.pop(e));
  q.push(ev(Type::Head, 99));  // wraps around the buffer
  TEST_ASSERT_TRUE(q.pop(e));
  TEST_ASSERT_EQUAL_UINT32(99, e.ms);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_line_formats);
  RUN_TEST(test_tag_events);
  RUN_TEST(test_storage_events);
  RUN_TEST(test_format_truncates_safely);
  RUN_TEST(test_stats_head_and_direction);
  RUN_TEST(test_stats_motor_run_time);
  RUN_TEST(test_stats_params_flux_and_media);
  RUN_TEST(test_queue_order_and_overflow);
  return UNITY_END();
}
