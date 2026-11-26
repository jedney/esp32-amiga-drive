// Host unit tests for lib/WebUtil: the captive DNS reply builder.
// Run:  pio test -e native
#include <unity.h>

#include <string.h>

#include <string>
#include <vector>

#include "DnsReply.h"

void setUp() {}
void tearDown() {}

static const uint32_t IP = 0x01020304;  // 1.2.3.4

// A query for `name` ("example.com"), type and class, with optional extra bytes after it.
static std::vector<uint8_t> query(const char *name, uint16_t type = 1, uint16_t cls = 1, uint16_t qd = 1,
                                  uint16_t flags = 0x0100) {
  std::vector<uint8_t> q = {0xAB, 0xCD, (uint8_t)(flags >> 8), (uint8_t)flags, (uint8_t)(qd >> 8), (uint8_t)qd,
                            0, 0, 0, 0, 0, 0};
  const char *p = name;
  while (*p) {
    const char *dot = strchr(p, '.');
    const size_t n = dot ? (size_t)(dot - p) : strlen(p);
    q.push_back((uint8_t)n);
    q.insert(q.end(), p, p + n);
    p += n + (dot ? 1 : 0);
  }
  q.push_back(0);
  q.push_back((uint8_t)(type >> 8));
  q.push_back((uint8_t)type);
  q.push_back((uint8_t)(cls >> 8));
  q.push_back((uint8_t)cls);
  return q;
}

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static void test_a_query_answered() {
  const std::vector<uint8_t> q = query("example.com");
  uint8_t out[512];
  size_t n = 0;
  TEST_ASSERT_TRUE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  TEST_ASSERT_EQUAL_UINT32(q.size() + 16, n);
  TEST_ASSERT_EQUAL_HEX16(0xABCD, be16(out));     // ID
  TEST_ASSERT_EQUAL_HEX16(0x8580, be16(out + 2)); // QR AA RD RA, NOERROR
  TEST_ASSERT_EQUAL_UINT16(1, be16(out + 4));     // QD
  TEST_ASSERT_EQUAL_UINT16(1, be16(out + 6));     // AN
  TEST_ASSERT_EQUAL_UINT16(0, be16(out + 8));
  TEST_ASSERT_EQUAL_UINT16(0, be16(out + 10));
  TEST_ASSERT_EQUAL_MEMORY(q.data() + 12, out + 12, q.size() - 12);  // question copied
  const uint8_t *a = out + q.size();
  TEST_ASSERT_EQUAL_HEX16(0xC00C, be16(a));       // name pointer
  TEST_ASSERT_EQUAL_UINT16(1, be16(a + 2));       // A
  TEST_ASSERT_EQUAL_UINT16(1, be16(a + 4));       // IN
  TEST_ASSERT_EQUAL_UINT32(60, (uint32_t)be16(a + 6) << 16 | be16(a + 8));
  TEST_ASSERT_EQUAL_UINT16(4, be16(a + 10));
  const uint8_t addr[] = {1, 2, 3, 4};
  TEST_ASSERT_EQUAL_MEMORY(addr, a + 12, 4);
}

static void test_rd_bit_copied() {
  const std::vector<uint8_t> q = query("a.b", 1, 1, 1, 0x0000);  // RD clear
  uint8_t out[512];
  size_t n;
  TEST_ASSERT_TRUE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  TEST_ASSERT_EQUAL_HEX16(0x8480, be16(out + 2));
}

static void test_aaaa_gets_no_answer() {
  const std::vector<uint8_t> q = query("connectivitycheck.gstatic.com", 28);
  uint8_t out[512];
  size_t n;
  TEST_ASSERT_TRUE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  TEST_ASSERT_EQUAL_UINT32(q.size(), n);
  TEST_ASSERT_EQUAL_HEX16(0x8580, be16(out + 2));  // NOERROR
  TEST_ASSERT_EQUAL_UINT16(0, be16(out + 6));      // no answers
}

static void test_any_type_answered() {
  const std::vector<uint8_t> q = query("x.y", 255, 255);
  uint8_t out[512];
  size_t n;
  TEST_ASSERT_TRUE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  TEST_ASSERT_EQUAL_UINT16(1, be16(out + 6));
}

static void test_multi_question_answers_first_only() {
  std::vector<uint8_t> q = query("first.example", 1, 1, 2);
  const std::vector<uint8_t> second = query("second.example");
  q.insert(q.end(), second.begin() + 12, second.end());
  uint8_t out[512];
  size_t n;
  TEST_ASSERT_TRUE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  const size_t firstLen = q.size() - (second.size() - 12);
  TEST_ASSERT_EQUAL_UINT32(firstLen + 16, n);
  TEST_ASSERT_EQUAL_UINT16(1, be16(out + 4));
  TEST_ASSERT_EQUAL_UINT16(1, be16(out + 6));
}

static void test_edns_additional_ignored() {
  std::vector<uint8_t> q = query("example.com");
  q[11] = 1;  // ARCOUNT 1: an OPT record follows
  const uint8_t opt[] = {0, 0, 41, 0x10, 0, 0, 0, 0, 0, 0, 0};
  q.insert(q.end(), opt, opt + sizeof opt);
  uint8_t out[512];
  size_t n;
  TEST_ASSERT_TRUE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  TEST_ASSERT_EQUAL_UINT32(q.size() - sizeof opt + 16, n);
  TEST_ASSERT_EQUAL_UINT16(0, be16(out + 10));
}

static void test_malformed_dropped() {
  uint8_t out[512];
  size_t n;
  const std::vector<uint8_t> good = query("example.com");
  // Shorter than a header, and every truncation of the question.
  for (size_t len = 0; len < good.size(); len++)
    TEST_ASSERT_FALSE_MESSAGE(dns::buildReply(good.data(), len, IP, out, sizeof out, &n), "truncated");
  // A response, not a query.
  std::vector<uint8_t> q = query("example.com", 1, 1, 1, 0x8100);
  TEST_ASSERT_FALSE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  // Opcode 2 (status).
  q = query("example.com", 1, 1, 1, 0x1000);
  TEST_ASSERT_FALSE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  // No question.
  q = query("example.com", 1, 1, 0);
  TEST_ASSERT_FALSE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  // A compression pointer in the question.
  q = query("example.com");
  q[12] = 0xC0;
  TEST_ASSERT_FALSE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  // A label running past the end.
  q = query("example.com");
  q[12] = 60;
  TEST_ASSERT_FALSE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  // A name longer than 255 bytes.
  std::string longName;
  for (int i = 0; i < 5; i++) longName += std::string(60, 'a') + ".";
  longName += "com";
  q = query(longName.c_str());
  TEST_ASSERT_FALSE(dns::buildReply(q.data(), q.size(), IP, out, sizeof out, &n));
  // Output buffer too small.
  TEST_ASSERT_FALSE(dns::buildReply(good.data(), good.size(), IP, out, good.size() + 15, &n));
  TEST_ASSERT_TRUE(dns::buildReply(good.data(), good.size(), IP, out, good.size() + 16, &n));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_a_query_answered);
  RUN_TEST(test_rd_bit_copied);
  RUN_TEST(test_aaaa_gets_no_answer);
  RUN_TEST(test_any_type_answered);
  RUN_TEST(test_multi_question_answers_first_only);
  RUN_TEST(test_edns_additional_ignored);
  RUN_TEST(test_malformed_dropped);
  return UNITY_END();
}
