// Host unit tests for lib/LogRing: wraparound, the gap signal, long lines, sequence numbers.
// Run:  pio test -e native
#include <unity.h>

#include <string.h>

#include <string>
#include <vector>

#include "LogRing.h"

using namespace logring;

void setUp() {}
void tearDown() {}

static uint32_t add(Ring &r, const std::string &s, Src src = Src::Console, char level = 'I', uint32_t ms = 0) {
  return r.append(ms, src, level, s.c_str(), s.size());
}

static std::vector<std::string> all(const Ring &r, uint32_t since = 0, ReadResult *res = nullptr,
                                    size_t maxBytes = 1u << 20) {
  std::vector<std::string> v;
  ReadResult x = r.read(since, maxBytes, [&](const Line &l) { v.push_back(std::string(l.text, l.len)); });
  if (res) *res = x;
  return v;
}

static void test_empty() {
  uint8_t mem[256];
  Ring r(mem, sizeof mem);
  TEST_ASSERT_EQUAL_UINT32(0, r.firstSeq());
  TEST_ASSERT_EQUAL_UINT32(0, r.lastSeq());
  ReadResult res;
  TEST_ASSERT_EQUAL(0, all(r, 0, &res).size());
  TEST_ASSERT_FALSE(res.gap);
  TEST_ASSERT_EQUAL_UINT32(0, res.lastSeq);
}

static void test_fields_and_newline_stripped() {
  uint8_t mem[256];
  Ring r(mem, sizeof mem);
  TEST_ASSERT_EQUAL_UINT32(1, add(r, "hello\r\n", Src::Sys, 'W', 1234));
  Line got;
  std::string text;
  r.read(0, 100, [&](const Line &l) { got = l; text.assign(l.text, l.len); });
  TEST_ASSERT_EQUAL_UINT32(1, got.seq);
  TEST_ASSERT_EQUAL_UINT32(1234, got.ms);
  TEST_ASSERT_TRUE(got.src == Src::Sys);
  TEST_ASSERT_EQUAL_CHAR('W', got.level);
  TEST_ASSERT_EQUAL_STRING("hello", text.c_str());
  TEST_ASSERT_EQUAL_STRING("sys", srcName(Src::Sys));
}

static void test_wraparound_drops_oldest() {
  uint8_t mem[100];  // each "line N" entry is 12 + 6 = 18 bytes: 5 fit
  Ring r(mem, sizeof mem);
  for (int i = 0; i < 23; i++) add(r, "line " + std::to_string(i % 10));
  TEST_ASSERT_EQUAL(5, r.lines());
  TEST_ASSERT_EQUAL_UINT32(19, r.firstSeq());
  TEST_ASSERT_EQUAL_UINT32(23, r.lastSeq());
  TEST_ASSERT_EQUAL_UINT32(18, r.dropped());
  std::vector<std::string> v = all(r);
  TEST_ASSERT_EQUAL(5, v.size());
  TEST_ASSERT_EQUAL_STRING("line 8", v[0].c_str());  // seq 19 = i 18
  TEST_ASSERT_EQUAL_STRING("line 2", v[4].c_str());  // seq 23 = i 22
}

static void test_mixed_lengths_wrap() {
  uint8_t mem[200];
  Ring r(mem, sizeof mem);
  std::vector<std::string> sent;
  for (int i = 0; i < 200; i++) {
    std::string s(i * 7 % 50, (char)('a' + i % 26));
    sent.push_back(s);
    add(r, s);
    // Whatever is held is exactly the newest lines, in order.
    std::vector<std::string> v = all(r);
    TEST_ASSERT_EQUAL(r.lines(), v.size());
    for (size_t k = 0; k < v.size(); k++) TEST_ASSERT_EQUAL_STRING(sent[sent.size() - v.size() + k].c_str(), v[k].c_str());
    TEST_ASSERT_TRUE(r.used() <= r.capacity());
  }
}

static void test_gap_signal() {
  uint8_t mem[100];
  Ring r(mem, sizeof mem);
  for (int i = 0; i < 10; i++) add(r, "line x");  // seq 6..10 held
  ReadResult res;
  std::vector<std::string> v = all(r, 2, &res);
  TEST_ASSERT_TRUE(res.gap);  // 3..5 lost
  TEST_ASSERT_EQUAL(5, v.size());
  all(r, 5, &res);
  TEST_ASSERT_FALSE(res.gap);  // the next line wanted is the oldest held
  TEST_ASSERT_EQUAL(5, res.lines);
  all(r, 10, &res);
  TEST_ASSERT_FALSE(res.gap);
  TEST_ASSERT_EQUAL(0, res.lines);
  TEST_ASSERT_EQUAL_UINT32(10, res.lastSeq);
}

static void test_since_and_max_bytes() {
  uint8_t mem[1024];
  Ring r(mem, sizeof mem);
  for (int i = 1; i <= 10; i++) add(r, "0123456789");  // 10 bytes each
  ReadResult res;
  std::vector<std::string> v = all(r, 3, &res, 25);  // stops once 25 bytes are reached: 3 lines
  TEST_ASSERT_EQUAL(3, v.size());
  TEST_ASSERT_EQUAL_UINT32(6, res.lastSeq);
  v = all(r, 6, &res, 1);  // always at least one line
  TEST_ASSERT_EQUAL(1, v.size());
  TEST_ASSERT_EQUAL_UINT32(7, res.lastSeq);
}

static void test_long_line_truncated() {
  uint8_t mem[64];
  Ring r(mem, sizeof mem);
  add(r, "short");
  std::string big(500, 'z');
  TEST_ASSERT_EQUAL_UINT32(2, add(r, big));
  std::vector<std::string> v = all(r);
  TEST_ASSERT_EQUAL(1, v.size());  // it took the whole ring
  TEST_ASSERT_EQUAL(64 - Ring::HEADER, v[0].size());
  add(r, "after");
  v = all(r);
  TEST_ASSERT_EQUAL(1, v.size());
  TEST_ASSERT_EQUAL_STRING("after", v[0].c_str());

  uint8_t mem2[4096];
  Ring r2(mem2, sizeof mem2, 100);  // maxLine
  add(r2, big);
  v = all(r2);
  TEST_ASSERT_EQUAL(100, v[0].size());
}

static void test_sequence_continuity() {
  uint8_t mem[300];
  Ring r(mem, sizeof mem);
  uint32_t last = 0;
  for (int i = 0; i < 1000; i++) {
    const uint32_t s = add(r, std::string(i % 30, 'q'));
    TEST_ASSERT_EQUAL_UINT32(last + 1, s);
    last = s;
  }
  uint32_t expect = r.firstSeq();
  r.read(0, 1u << 20, [&](const Line &l) { TEST_ASSERT_EQUAL_UINT32(expect++, l.seq); });
  TEST_ASSERT_EQUAL_UINT32(r.lastSeq() + 1, expect);
}

static void test_empty_line() {
  uint8_t mem[64];
  Ring r(mem, sizeof mem);
  add(r, "\n");
  std::vector<std::string> v = all(r);
  TEST_ASSERT_EQUAL(1, v.size());
  TEST_ASSERT_EQUAL_STRING("", v[0].c_str());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_empty);
  RUN_TEST(test_fields_and_newline_stripped);
  RUN_TEST(test_wraparound_drops_oldest);
  RUN_TEST(test_mixed_lengths_wrap);
  RUN_TEST(test_gap_signal);
  RUN_TEST(test_since_and_max_bytes);
  RUN_TEST(test_long_line_truncated);
  RUN_TEST(test_sequence_continuity);
  RUN_TEST(test_empty_line);
  return UNITY_END();
}
