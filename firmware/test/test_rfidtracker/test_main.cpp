// Host unit tests for lib/RfidTracker: arrival after two reads, removal after removeMs, quick
// swaps, flicker, a tag held still for minutes, unsure polls and forgetting.
// Run:  pio test -e native
#include <unity.h>

#include <string>
#include <vector>

#include "RfidTracker.h"

using namespace rfidtrack;

void setUp() {}
void tearDown() {}

namespace {

const std::string A = "E992B029", B = "77CF858E";
constexpr uint32_t POLL = 150;

struct Rig {
  Tracker t{1500};
  uint32_t now = 0;
  std::vector<Event> all;
  // One poll; returns its events.
  std::vector<Event> poll(const std::string &uid) {
    now += POLL;
    std::vector<Event> ev;
    t.update(now, uid, ev);
    all.insert(all.end(), ev.begin(), ev.end());
    return ev;
  }
};

void expect(const std::vector<Event> &ev, std::vector<std::pair<Event::Type, std::string>> want) {
  TEST_ASSERT_EQUAL_UINT32(want.size(), ev.size());
  for (size_t i = 0; i < want.size(); i++) {
    TEST_ASSERT_EQUAL_INT(want[i].first, ev[i].type);
    TEST_ASSERT_EQUAL_STRING(want[i].second.c_str(), ev[i].uid.c_str());
  }
}

}  // namespace

void test_arrives_after_two_reads() {
  Rig r;
  expect(r.poll(A), {});
  TEST_ASSERT_EQUAL_STRING("", r.t.present().c_str());
  expect(r.poll(A), {{Event::Arrived, A}});
  TEST_ASSERT_EQUAL_STRING(A.c_str(), r.t.present().c_str());
  expect(r.poll(A), {});
}

void test_leaves_after_remove_ms() {
  Rig r;
  r.poll(A);
  r.poll(A);
  // Gone: nothing until 1500 ms have passed since the last read.
  for (int i = 0; i < 9; i++) expect(r.poll(""), {});
  expect(r.poll(""), {{Event::Left, A}});
  TEST_ASSERT_EQUAL_STRING("", r.t.present().c_str());
  expect(r.poll(""), {});
}

void test_missed_polls_shorter_than_remove_ms() {
  Rig r;
  r.poll(A);
  r.poll(A);
  for (int round = 0; round < 50; round++) {
    for (int i = 0; i < 8; i++) r.poll("");  // 1200 ms without a read
    r.poll(A);
  }
  expect(r.all, {{Event::Arrived, A}});
}

void test_flicker() {
  Rig r;
  r.poll(A);
  r.poll(A);
  for (int i = 0; i < 200; i++) r.poll(i % 2 ? A : "");
  expect(r.all, {{Event::Arrived, A}});
  // Before it arrives, one read and a long gap don't add up to an arrival.
  Rig s;
  s.poll(B);
  for (int i = 0; i < 12; i++) s.poll("");
  expect(s.poll(B), {});
  expect(s.poll(B), {{Event::Arrived, B}});
}

void test_quick_swap() {
  Rig r;
  r.poll(A);
  r.poll(A);
  expect(r.poll(B), {});  // one read of B isn't enough
  expect(r.poll(B), {{Event::Left, A}, {Event::Arrived, B}});
  TEST_ASSERT_EQUAL_STRING(B.c_str(), r.t.present().c_str());
  // A stray read of A between reads of B doesn't replace B.
  r.poll(A);
  r.poll(B);
  r.poll(A);
  r.poll(B);
  TEST_ASSERT_EQUAL_STRING(B.c_str(), r.t.present().c_str());
}

void test_held_still_for_minutes() {
  Rig r;
  for (int i = 0; i < 5 * 60 * 1000 / (int)POLL; i++) r.poll(A);
  expect(r.all, {{Event::Arrived, A}});
}

void test_unsure_polls_hold_the_tag() {
  Rig r;
  r.poll(A);
  r.poll(A);
  for (int i = 0; i < 40; i++) {
    r.now += POLL;
    r.t.unsure(r.now);  // two tags on the reader, say
  }
  expect(r.poll(""), {});
  TEST_ASSERT_EQUAL_STRING(A.c_str(), r.t.present().c_str());
}

void test_forget_and_remove_ms() {
  Rig r;
  r.poll(A);
  r.poll(A);
  r.t.forget();
  TEST_ASSERT_EQUAL_STRING("", r.t.present().c_str());
  for (int i = 0; i < 20; i++) r.poll("");
  expect(r.all, {{Event::Arrived, A}});  // no Left
  r.t.setRemoveMs(500);
  r.poll(B);
  r.poll(B);
  for (int i = 0; i < 3; i++) expect(r.poll(""), {});
  expect(r.poll(""), {{Event::Left, B}});  // 600 ms >= 500
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_arrives_after_two_reads);
  RUN_TEST(test_leaves_after_remove_ms);
  RUN_TEST(test_missed_polls_shorter_than_remove_ms);
  RUN_TEST(test_flicker);
  RUN_TEST(test_quick_swap);
  RUN_TEST(test_held_still_for_minutes);
  RUN_TEST(test_unsure_polls_hold_the_tag);
  RUN_TEST(test_forget_and_remove_ms);
  return UNITY_END();
}
