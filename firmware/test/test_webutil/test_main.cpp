// Host unit tests for lib/WebUtil: the captive DNS reply builder, URL/query/route parsing, the
// Host/Origin guard, ETags and UTF-8 cleanup.
// Run:  pio test -e native
#include <unity.h>

#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "DnsReply.h"
#include "WebUtil.h"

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

// ------------------------------------------------------------------ WebUtil.h
using webutil::HostNames;

static void test_url_decode() {
  std::string o;
  TEST_ASSERT_TRUE(webutil::urlDecode("a%20b%2Fc", &o));
  TEST_ASSERT_EQUAL_STRING("a b/c", o.c_str());
  TEST_ASSERT_TRUE(webutil::urlDecode("a+b", &o));
  TEST_ASSERT_EQUAL_STRING("a+b", o.c_str());
  TEST_ASSERT_TRUE(webutil::urlDecode("a+b", &o, true));
  TEST_ASSERT_EQUAL_STRING("a b", o.c_str());
  TEST_ASSERT_TRUE(webutil::urlDecode("%C3%A9", &o));
  TEST_ASSERT_EQUAL_STRING("\xC3\xA9", o.c_str());
  TEST_ASSERT_FALSE(webutil::urlDecode("%4", &o));
  TEST_ASSERT_FALSE(webutil::urlDecode("abc%", &o));
  TEST_ASSERT_FALSE(webutil::urlDecode("%zz", &o));
  TEST_ASSERT_FALSE(webutil::urlDecode("%00", &o));  // an encoded NUL
}

static void test_query() {
  webutil::Query q = webutil::parseQuery("?since=42&max=8192&name=Deluxe+Paint%20V&flag&bad=%zz&=x&since=7");
  long long v = 0;
  TEST_ASSERT_TRUE(q.getInt("since", &v));
  TEST_ASSERT_EQUAL(42, (int)v);  // the first one
  TEST_ASSERT_TRUE(q.getInt("max", &v));
  TEST_ASSERT_EQUAL(8192, (int)v);
  TEST_ASSERT_EQUAL_STRING("Deluxe Paint V", q.get("name").c_str());
  TEST_ASSERT_TRUE(q.has("flag"));
  TEST_ASSERT_EQUAL_STRING("", q.get("flag", "x").c_str());
  TEST_ASSERT_FALSE(q.has("bad"));  // bad escape: skipped
  TEST_ASSERT_EQUAL_STRING("dflt", q.get("missing", "dflt").c_str());
  TEST_ASSERT_FALSE(q.getInt("name", &v));
  TEST_ASSERT_FALSE(q.getInt("missing", &v));
  q = webutil::parseQuery("n=-5&e=&big=1234567890123456789");
  TEST_ASSERT_TRUE(q.getInt("n", &v));
  TEST_ASSERT_EQUAL(-5, (int)v);
  TEST_ASSERT_FALSE(q.getInt("e", &v));
  TEST_ASSERT_FALSE(q.getInt("big", &v));  // too long to be safe
  TEST_ASSERT_EQUAL(0, (int)webutil::parseQuery("").items.size());
}

static void test_route_match() {
  std::vector<std::string> p;
  TEST_ASSERT_TRUE(webutil::matchRoute("/api/info", "/api/info", &p));
  TEST_ASSERT_EQUAL(0, (int)p.size());
  TEST_ASSERT_TRUE(webutil::matchRoute("/api/info", "/api/info/", &p));  // a trailing slash is the same
  TEST_ASSERT_FALSE(webutil::matchRoute("/api/info", "/api/infos"));
  TEST_ASSERT_TRUE(webutil::matchRoute("/api/disks/*", "/api/disks/d42", &p));
  TEST_ASSERT_EQUAL(1, (int)p.size());
  TEST_ASSERT_EQUAL_STRING("d42", p[0].c_str());
  TEST_ASSERT_FALSE(webutil::matchRoute("/api/disks/*", "/api/disks"));
  TEST_ASSERT_FALSE(webutil::matchRoute("/api/disks/*", "/api/disks/a/b"));
  TEST_ASSERT_TRUE(webutil::matchRoute("/api/tags/*/x/*", "/api/tags/04A1/x/%20y", &p));
  TEST_ASSERT_EQUAL(2, (int)p.size());
  TEST_ASSERT_EQUAL_STRING(" y", p[1].c_str());
  TEST_ASSERT_TRUE(webutil::matchRoute("/files/**", "/files/a/b/c.adf", &p));
  TEST_ASSERT_EQUAL_STRING("a/b/c.adf", p[0].c_str());
  TEST_ASSERT_TRUE(webutil::matchRoute("/files/**", "/files", &p));
  TEST_ASSERT_EQUAL_STRING("", p[0].c_str());
  TEST_ASSERT_FALSE(webutil::matchRoute("/api/disks/*", "/api/disks/a%2Fb"));  // an encoded '/'
  TEST_ASSERT_FALSE(webutil::matchRoute("/api/disks/*", "/api/disks/%zz"));
  std::vector<std::string> seg;
  TEST_ASSERT_TRUE(webutil::splitPath("//api///x/", &seg));
  TEST_ASSERT_EQUAL(2, (int)seg.size());
}

static HostNames names() {
  HostNames n;
  n.staIp = 0xC0A80132;  // 192.168.1.50
  n.apIp = 0x01020304;   // 1.2.3.4
  n.host = "amigadrive";
  return n;
}

static void test_host_allowed() {
  const HostNames n = names();
  TEST_ASSERT_TRUE(webutil::hostAllowed("1.2.3.4", n));
  TEST_ASSERT_TRUE(webutil::hostAllowed("1.2.3.4:80", n));
  TEST_ASSERT_TRUE(webutil::hostAllowed("192.168.1.50", n));
  TEST_ASSERT_TRUE(webutil::hostAllowed("192.168.1.50:8080", n));
  TEST_ASSERT_TRUE(webutil::hostAllowed("amigadrive", n));
  TEST_ASSERT_TRUE(webutil::hostAllowed("AmigaDrive.LOCAL", n));
  TEST_ASSERT_TRUE(webutil::hostAllowed("amigadrive.local.", n));
  TEST_ASSERT_TRUE(webutil::hostAllowed("amigadrive.local:80", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("evil.example", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("amigadrive.local.evil.example", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("192.168.1.51", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("connectivitycheck.gstatic.com", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("1.2.3.4:", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("1.2.3.4:http", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("[::1]:80", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("1.2.3.04x", n));
  TEST_ASSERT_FALSE(webutil::hostAllowed("amigadrive.local\r\nX: y", n));
  HostNames none;  // no station address, no name: only what is configured counts
  none.apIp = 0x01020304;
  TEST_ASSERT_FALSE(webutil::hostAllowed("0.0.0.0", none));
  TEST_ASSERT_FALSE(webutil::hostAllowed("amigadrive.local", none));
  TEST_ASSERT_TRUE(webutil::hostAllowed("1.2.3.4", none));
}

static void test_origin() {
  const HostNames n = names();
  webutil::Origin o;
  TEST_ASSERT_TRUE(webutil::parseOrigin("http://LocalHost:8080", &o));
  TEST_ASSERT_EQUAL_STRING("localhost", o.host.c_str());
  TEST_ASSERT_EQUAL(8080, o.port);
  TEST_ASSERT_TRUE(webutil::parseOrigin("https://x.example", &o));
  TEST_ASSERT_EQUAL(443, o.port);
  TEST_ASSERT_FALSE(webutil::parseOrigin("null", &o));
  TEST_ASSERT_FALSE(webutil::parseOrigin("http://x.example/path", &o));
  TEST_ASSERT_FALSE(webutil::parseOrigin("http://user@x.example", &o));
  TEST_ASSERT_FALSE(webutil::parseOrigin("ftp://x.example", &o));
  TEST_ASSERT_FALSE(webutil::parseOrigin("http://x.example:99999", &o));
  TEST_ASSERT_TRUE(webutil::sameOrigin("http://localhost:8080", "HTTP://localhost:8080"));
  TEST_ASSERT_TRUE(webutil::sameOrigin("http://a.example", "http://a.example:80"));
  TEST_ASSERT_FALSE(webutil::sameOrigin("http://a.example", "https://a.example"));

  TEST_ASSERT_TRUE(webutil::originAllowed("http://1.2.3.4", n));
  TEST_ASSERT_TRUE(webutil::originAllowed("http://amigadrive.local", n));
  TEST_ASSERT_TRUE(webutil::originAllowed("http://192.168.1.50:80", n));
  TEST_ASSERT_FALSE(webutil::originAllowed("https://amigadrive.local", n));  // the drive serves http only
  TEST_ASSERT_FALSE(webutil::originAllowed("http://evil.example", n));
  TEST_ASSERT_FALSE(webutil::originAllowed("null", n));
  TEST_ASSERT_FALSE(webutil::originAllowed("", n));
  TEST_ASSERT_FALSE(webutil::originAllowed("http://localhost:8080", n));
  TEST_ASSERT_TRUE(webutil::originAllowed("http://localhost:8080", n, "http://localhost:8080"));
  TEST_ASSERT_FALSE(webutil::originAllowed("http://localhost:8081", n, "http://localhost:8080"));
}

static void test_etag() {
  TEST_ASSERT_EQUAL_STRING("\"0123abcd\"", webutil::quoteEtag("0123abcd").c_str());
  TEST_ASSERT_TRUE(webutil::etagMatches("\"0123abcd\"", "0123abcd"));
  TEST_ASSERT_TRUE(webutil::etagMatches("W/\"0123abcd\"", "0123abcd"));
  TEST_ASSERT_TRUE(webutil::etagMatches("\"x\", \"0123abcd\"", "0123abcd"));
  TEST_ASSERT_TRUE(webutil::etagMatches("*", "0123abcd"));
  TEST_ASSERT_FALSE(webutil::etagMatches("\"0123abce\"", "0123abcd"));
  TEST_ASSERT_FALSE(webutil::etagMatches("\"0123abc\"", "0123abcd"));
  TEST_ASSERT_FALSE(webutil::etagMatches("", "0123abcd"));
  TEST_ASSERT_FALSE(webutil::etagMatches("\"0123abcd", "0123abcd"));  // unterminated
  TEST_ASSERT_TRUE(webutil::etagMatches("junk, \"0123abcd\"", "0123abcd"));
}

static void test_utf8() {
  TEST_ASSERT_TRUE(webutil::utf8Valid("plain", 5));
  TEST_ASSERT_TRUE(webutil::utf8Valid("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x92\xBE", 9));  // é € 💾
  TEST_ASSERT_FALSE(webutil::utf8Valid("\xE9", 1));          // Latin-1 é
  TEST_ASSERT_FALSE(webutil::utf8Valid("\xC0\xAF", 2));      // overlong
  TEST_ASSERT_FALSE(webutil::utf8Valid("\xED\xA0\x80", 3));  // surrogate
  TEST_ASSERT_FALSE(webutil::utf8Valid("\xF4\x90\x80\x80", 4));  // past U+10FFFF
  TEST_ASSERT_FALSE(webutil::utf8Valid("\xE2\x82", 2));      // truncated
  std::string s = "{\"t\":\"Caf\xE9 \xC3\xA9\"}";
  webutil::sanitizeUtf8(&s);
  TEST_ASSERT_EQUAL_STRING("{\"t\":\"Caf\xEF\xBF\xBD \xC3\xA9\"}", s.c_str());
  std::string e;
  const char raw[] = "a\"b\\c\nd\x01\xE9\xC3\xA9";
  webutil::jsonEscape(&e, raw, sizeof raw - 1);
  TEST_ASSERT_EQUAL_STRING("a\\\"b\\\\c\\nd\\u0001\xEF\xBF\xBD\xC3\xA9", e.c_str());
}

// ---- streaming base64 and the JSON string scanner (the OpenAI label image)

static void appendBytes(void *ctx, const uint8_t *d, size_t n) { ((std::string *)ctx)->append((const char *)d, n); }
static void appendChars(void *ctx, const char *d, size_t n) { ((std::string *)ctx)->append(d, n); }

static std::string b64(const std::string &in) {
  static const char *A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const uint32_t v = (uint8_t)in[i] << 16 | (uint8_t)in[i + 1] << 8 | (uint8_t)in[i + 2];
    o += A[v >> 18 & 63], o += A[v >> 12 & 63], o += A[v >> 6 & 63], o += A[v & 63];
  }
  if (in.size() - i == 1) {
    const uint32_t v = (uint8_t)in[i] << 16;
    o += A[v >> 18 & 63], o += A[v >> 12 & 63], o += "==";
  } else if (in.size() - i == 2) {
    const uint32_t v = (uint8_t)in[i] << 16 | (uint8_t)in[i + 1] << 8;
    o += A[v >> 18 & 63], o += A[v >> 12 & 63], o += A[v >> 6 & 63], o += '=';
  }
  return o;
}

// Decodes `text` fed in pieces of `step` bytes.
static bool decodeIn(const std::string &text, size_t step, std::string *out) {
  out->clear();
  webutil::Base64Decoder d(appendBytes, out);
  for (size_t i = 0; i < text.size(); i += step) d.feed(text.data() + i, std::min(step, text.size() - i));
  return d.finish();
}

void test_base64_decoder() {
  std::string data;
  for (int i = 0; i < 1000; i++) data += (char)(i * 37 + 11);
  for (size_t len : {0u, 1u, 2u, 3u, 4u, 5u, 998u, 999u, 1000u}) {
    const std::string part = data.substr(0, len), enc = b64(part);
    for (size_t step : {1u, 2u, 3u, 5u, 7u, 64u, 4096u}) {
      std::string out;
      TEST_ASSERT_TRUE(decodeIn(enc, step, &out));
      TEST_ASSERT_TRUE(out == part);
    }
  }
  std::string out;
  TEST_ASSERT_TRUE(decodeIn("SGVs\r\nbG8=", 3, &out));  // line breaks are skipped
  TEST_ASSERT_EQUAL_STRING("Hello", out.c_str());
  TEST_ASSERT_FALSE(decodeIn("SGVs*G8=", 4, &out));      // invalid character
  TEST_ASSERT_FALSE(decodeIn("SGVsbG8=QQ==", 4, &out));  // data after the padding
  TEST_ASSERT_FALSE(decodeIn("SGVsbG8", 4, &out));       // a quantum cut short
  TEST_ASSERT_FALSE(decodeIn("SGVsbA=", 2, &out));       // one '=' where two belong
  TEST_ASSERT_FALSE(decodeIn("S===", 1, &out));
}

static std::string scan(const char *key, const std::string &json, size_t step, bool *complete = nullptr) {
  std::string out;
  webutil::JsonStringStream s(key, appendChars, &out);
  for (size_t i = 0; i < json.size(); i += step) s.feed(json.data() + i, std::min(step, json.size() - i));
  if (complete) *complete = s.complete();
  return out;
}

void test_json_string_stream() {
  const std::string big(5000, 'Q');
  const std::string json = "{\"created\":1,\"note\":\"a \\\"b64_json\\\": \\\"no\\\"\",\"data\":[{\"b64_json\" : \"" + big +
                           "\\/x\\n\",\"other\":\"y\"}],\"b64_json\":\"second\"}";
  for (size_t step : {1u, 2u, 3u, 7u, 100u, 10000u}) {
    bool done = false;
    const std::string got = scan("b64_json", json, step, &done);
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_TRUE(got == big + "/x\n");
  }
  bool done = true;
  TEST_ASSERT_EQUAL_STRING("", scan("b64_json", "{\"x\":\"b64_json\",\"b64_json\":null}", 1, &done).c_str());
  TEST_ASSERT_FALSE(done);
  TEST_ASSERT_EQUAL_STRING("v", scan("result", "{\"output\":[{\"type\":\"image_generation_call\",\"result\":\"v\"}]}", 2).c_str());
  TEST_ASSERT_EQUAL_STRING("a?b", scan("k", "{\"k\":\"a\\u00e9b\"}", 1).c_str());
  scan("k", "{\"k\":\"unterminated", 3, &done);
  TEST_ASSERT_FALSE(done);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_base64_decoder);
  RUN_TEST(test_json_string_stream);
  RUN_TEST(test_url_decode);
  RUN_TEST(test_query);
  RUN_TEST(test_route_match);
  RUN_TEST(test_host_allowed);
  RUN_TEST(test_origin);
  RUN_TEST(test_etag);
  RUN_TEST(test_utf8);
  RUN_TEST(test_a_query_answered);
  RUN_TEST(test_rd_bit_copied);
  RUN_TEST(test_aaaa_gets_no_answer);
  RUN_TEST(test_any_type_answered);
  RUN_TEST(test_multi_question_answers_first_only);
  RUN_TEST(test_edns_additional_ignored);
  RUN_TEST(test_malformed_dropped);
  return UNITY_END();
}
