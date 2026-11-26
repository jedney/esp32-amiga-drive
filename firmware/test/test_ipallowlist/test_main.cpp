// Host unit tests for lib/IpAllowlist: parsing, masking, defaults, the always-allowed setup
// network, matching across range boundaries, lockout detection.
// Run:  pio test -e native
#include <unity.h>

#include "IpAllowlist.h"

using namespace ipallow;

void setUp() {}
void tearDown() {}

static uint32_t ip(const char *s) {
  uint32_t v = 0;
  TEST_ASSERT_TRUE_MESSAGE(parseIp(s, &v), s);
  return v;
}

static Entry entry(const char *s) {
  Entry e;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(parse(s, &e, &err), err.c_str());
  return e;
}

static void test_parse_ip() {
  TEST_ASSERT_EQUAL_HEX32(0xC0A80102, ip("192.168.1.2"));
  TEST_ASSERT_EQUAL_HEX32(0, ip("0.0.0.0"));
  TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFF, ip("255.255.255.255"));
  uint32_t v;
  const char *bad[] = {"", "1.2.3", "1.2.3.4.5", "256.0.0.1", "1.2.3.-4", "1..3.4", " 1.2.3.4", "1.2.3.4 ",
                       "1.2.3.4x", "1.2.3.0004", "a.b.c.d", "+1.2.3.4"};
  for (const char *s : bad) TEST_ASSERT_FALSE_MESSAGE(parseIp(s, &v), s);
  TEST_ASSERT_EQUAL_STRING("192.168.1.2", ipStr(0xC0A80102).c_str());
}

static void test_parse_ranges() {
  Entry e = entry("192.168.1.0/24");
  TEST_ASSERT_EQUAL_HEX32(0xC0A80100, e.net);
  TEST_ASSERT_EQUAL_UINT8(24, e.bits);
  TEST_ASSERT_EQUAL_STRING("192.168.1.0/24", e.str().c_str());
  e = entry("10.1.2.3");  // a single address
  TEST_ASSERT_EQUAL_UINT8(32, e.bits);
  TEST_ASSERT_EQUAL_STRING("10.1.2.3/32", e.str().c_str());
  e = entry("0.0.0.0/0");  // everything
  TEST_ASSERT_EQUAL_UINT8(0, e.bits);
  TEST_ASSERT_TRUE(e.contains(ip("8.8.8.8")));
  TEST_ASSERT_TRUE(e.contains(ip("255.255.255.255")));
  e = entry("8.8.8.8/32");
  TEST_ASSERT_TRUE(e.contains(ip("8.8.8.8")));
  TEST_ASSERT_FALSE(e.contains(ip("8.8.8.9")));
}

static void test_parse_errors() {
  std::string err;
  Entry e;
  TEST_ASSERT_FALSE(parse("192.168.1.0/33", &e, &err));
  TEST_ASSERT_EQUAL_STRING("'192.168.1.0/33' isn't a valid range: the number after / must be 0-32.", err.c_str());
  const char *bad[] = {"192.168.1.0/", "192.168.1.0/-1", "192.168.1.0/2a", "192.168.1.0/024", "192.168.1/24",
                       "300.1.1.1/8", "", "/8", "192.168.1.0 /24"};
  for (const char *s : bad) TEST_ASSERT_FALSE_MESSAGE(parse(s, &e, &err), s);
}

static void test_host_bits_masked() {
  Entry e;
  bool masked = false;
  TEST_ASSERT_TRUE(parse("192.168.1.7/24", &e, nullptr, &masked));
  TEST_ASSERT_TRUE(masked);
  TEST_ASSERT_EQUAL_STRING("192.168.1.0/24", e.str().c_str());
  TEST_ASSERT_TRUE(parse("172.31.255.255/12", &e, nullptr, &masked));
  TEST_ASSERT_TRUE(masked);
  TEST_ASSERT_EQUAL_STRING("172.16.0.0/12", e.str().c_str());
  TEST_ASSERT_TRUE(parse("192.168.1.0/24", &e, nullptr, &masked));
  TEST_ASSERT_FALSE(masked);
}

static void test_defaults() {
  Allowlist a;
  const std::vector<std::string> d = Allowlist::defaultStrings();
  TEST_ASSERT_EQUAL_UINT32(3, d.size());
  TEST_ASSERT_EQUAL_STRING("10.0.0.0/8", d[0].c_str());
  TEST_ASSERT_EQUAL_STRING("172.16.0.0/12", d[1].c_str());
  TEST_ASSERT_EQUAL_STRING("192.168.0.0/16", d[2].c_str());
  TEST_ASSERT_TRUE(a.allowed(ip("10.0.0.1")));
  TEST_ASSERT_TRUE(a.allowed(ip("192.168.1.23")));
  TEST_ASSERT_TRUE(a.allowed(ip("172.20.1.1")));
  TEST_ASSERT_FALSE(a.allowed(ip("8.8.8.8")));
  TEST_ASSERT_FALSE(a.allowed(ip("100.64.0.1")));  // carrier-grade NAT isn't private
}

static void test_boundaries() {
  Allowlist a;
  // 172.16.0.0/12 is 172.16.0.0 .. 172.31.255.255
  TEST_ASSERT_FALSE(a.allowed(ip("172.15.255.255")));
  TEST_ASSERT_TRUE(a.allowed(ip("172.16.0.0")));
  TEST_ASSERT_TRUE(a.allowed(ip("172.31.255.255")));
  TEST_ASSERT_FALSE(a.allowed(ip("172.32.0.0")));
  // 192.168.0.0/16
  TEST_ASSERT_FALSE(a.allowed(ip("192.167.255.255")));
  TEST_ASSERT_FALSE(a.allowed(ip("192.169.0.0")));
  // 10.0.0.0/8
  TEST_ASSERT_FALSE(a.allowed(ip("9.255.255.255")));
  TEST_ASSERT_FALSE(a.allowed(ip("11.0.0.0")));
}

static void test_setup_network_always_allowed() {
  Allowlist a;
  a.set(std::vector<Entry>{});  // empty: only the setup network
  TEST_ASSERT_TRUE(a.allowed(ip("1.2.3.10")));
  TEST_ASSERT_TRUE(a.allowed(ip("1.2.3.255")));
  TEST_ASSERT_TRUE(a.allowed(ip("127.0.0.1")));
  TEST_ASSERT_FALSE(a.allowed(ip("1.2.4.1")));
  TEST_ASSERT_FALSE(a.allowed(ip("192.168.1.2")));
  TEST_ASSERT_EQUAL_STRING("1.2.3.0/24", apSubnet().str().c_str());
}

static void test_set_from_strings() {
  Allowlist a;
  std::string err;
  TEST_ASSERT_TRUE(a.set(std::vector<std::string>{"10.1.0.0/16", "8.8.8.8"}, &err));
  TEST_ASSERT_EQUAL_UINT32(2, a.entries().size());
  TEST_ASSERT_TRUE(a.allowed(ip("10.1.200.3")));
  TEST_ASSERT_FALSE(a.allowed(ip("10.2.0.1")));
  TEST_ASSERT_TRUE(a.allowed(ip("8.8.8.8")));
  // A bad item leaves the list as it was.
  TEST_ASSERT_FALSE(a.set(std::vector<std::string>{"192.168.0.0/16", "nonsense"}, &err));
  TEST_ASSERT_EQUAL_UINT32(2, a.entries().size());
  TEST_ASSERT_FALSE(a.allowed(ip("192.168.1.1")));
}

static void test_lockout() {
  const std::vector<Entry> cur = Allowlist::defaults();
  const uint32_t me = ip("192.168.1.23");
  TEST_ASSERT_TRUE(contains(cur, me));
  // Removing 192.168.0.0/16 would lock this client out.
  TEST_ASSERT_TRUE(wouldLockOut(cur, {entry("10.0.0.0/8"), entry("172.16.0.0/12")}, me));
  // Narrowing to a range that still holds it is fine.
  TEST_ASSERT_FALSE(wouldLockOut(cur, {entry("192.168.1.0/24")}, me));
  // A client on the setup network can't be locked out.
  TEST_ASSERT_FALSE(wouldLockOut(cur, {}, ip("1.2.3.11")));
  // A client not allowed now isn't "locked out" by the change.
  TEST_ASSERT_FALSE(wouldLockOut(cur, {}, ip("8.8.8.8")));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_parse_ip);
  RUN_TEST(test_parse_ranges);
  RUN_TEST(test_parse_errors);
  RUN_TEST(test_host_bits_masked);
  RUN_TEST(test_defaults);
  RUN_TEST(test_boundaries);
  RUN_TEST(test_setup_network_always_allowed);
  RUN_TEST(test_set_from_strings);
  RUN_TEST(test_lockout);
  return UNITY_END();
}
