// Host unit tests for lib/Tar: round trips, long names (ustar prefix and GNU 'L'), checksum and
// path-traversal refusals, one byte at a time, and archives made by Python's tarfile.
// Run:  pio test -e native
//
// fixture.tar (GNU format) and fixture_pax.tar (PAX format) were made with Python 3.13 tarfile:
//   manifest.json (12 bytes), images/ (a directory),
//   images/sd/<60 x a>/<60 x b>.adf (768 bytes: 0..255 three times; ustar prefix / GNU 'L'),
//   labels/<120 x c>.jpg (1000 x 'x'; GNU 'L' / pax path), [pax only: images/internal/Café/disk.adf "pax"],
//   empty.txt (0 bytes)
#include <unity.h>

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "Tar.h"

void setUp() {}
void tearDown() {}

namespace {

struct Got {
  std::string name;
  char type;
  std::string data;
};

struct Collect : tar::Handler {
  std::vector<Got> entries;
  bool ended = false;
  std::string refuseName;  // onEntry() returns false for this one
  bool onEntry(const tar::Entry &e) override {
    if (e.name == refuseName) return false;
    entries.push_back({e.name, e.type, ""});
    return true;
  }
  bool onData(const uint8_t *p, size_t n) override {
    entries.back().data.append((const char *)p, n);
    return true;
  }
  bool onEntryEnd() override { return true; }
  void onEnd() override { ended = true; }
};

std::string build(const std::vector<std::pair<std::string, std::string>> &files) {
  std::string out;
  tar::Writer w([&](const uint8_t *p, size_t n) {
    out.append((const char *)p, n);
    return true;
  });
  for (const auto &f : files) TEST_ASSERT_TRUE(w.add(f.first, f.second.data(), f.second.size(), 1764892800));
  TEST_ASSERT_TRUE(w.finish());
  TEST_ASSERT_EQUAL_UINT64(out.size(), w.bytes());
  return out;
}

bool parse(const std::string &t, Collect &c, size_t piece = 0, std::string *err = nullptr) {
  tar::Reader r(c);
  bool ok = true;
  if (!piece) ok = r.feed((const uint8_t *)t.data(), t.size());
  else
    for (size_t i = 0; ok && i < t.size(); i += piece)
      ok = r.feed((const uint8_t *)t.data() + i, t.size() - i < piece ? t.size() - i : piece);
  ok = ok && r.finish();
  if (err) *err = r.error();
  return ok;
}

std::string readFile(const char *path) {
  FILE *f = fopen(path, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
  std::string s;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
  fclose(f);
  return s;
}

std::string pattern(size_t n) {
  std::string s(n, 0);
  for (size_t i = 0; i < n; i++) s[i] = (char)(i * 7 + 3);
  return s;
}

}  // namespace

void test_round_trip() {
  const std::vector<std::pair<std::string, std::string>> files = {
      {"manifest.json", "{\"format\":1}"}, {"a/b.bin", pattern(512)}, {"a/c.bin", pattern(513)}, {"z", ""},
      {"big.bin", pattern(70000)}};
  const std::string t = build(files);
  TEST_ASSERT_EQUAL_UINT32(0, t.size() % 512);
  Collect c;
  TEST_ASSERT_TRUE(parse(t, c));
  TEST_ASSERT_TRUE(c.ended);
  TEST_ASSERT_EQUAL_UINT32(files.size(), c.entries.size());
  for (size_t i = 0; i < files.size(); i++) {
    TEST_ASSERT_EQUAL_STRING(files[i].first.c_str(), c.entries[i].name.c_str());
    TEST_ASSERT_TRUE(files[i].second == c.entries[i].data);
    TEST_ASSERT_EQUAL_CHAR('0', c.entries[i].type);
  }
}

void test_one_byte_at_a_time() {
  const std::string t = build({{"one", pattern(1000)}, {"two/three", pattern(5)}});
  for (size_t piece : {1u, 7u, 511u, 512u, 513u}) {
    Collect c;
    TEST_ASSERT_TRUE(parse(t, c, piece));
    TEST_ASSERT_EQUAL_UINT32(2, c.entries.size());
    TEST_ASSERT_TRUE(c.entries[0].data == pattern(1000));
    TEST_ASSERT_EQUAL_STRING("two/three", c.entries[1].name.c_str());
  }
}

void test_long_names() {
  const std::string viaPrefix = "images/sd/" + std::string(80, 'p') + "/" + std::string(90, 'q') + ".adf";  // splits
  const std::string viaGnu = "labels/" + std::string(150, 'r') + ".jpg";  // one segment over 100
  const std::string t = build({{viaPrefix, "1"}, {viaGnu, "22"}});
  // The first has no long-name entry: header, data block. The second has one ('L').
  TEST_ASSERT_EQUAL_CHAR('0', t[156]);
  TEST_ASSERT_EQUAL_CHAR('L', t[1024 + 156]);
  Collect c;
  TEST_ASSERT_TRUE(parse(t, c, 3));
  TEST_ASSERT_EQUAL_UINT32(2, c.entries.size());
  TEST_ASSERT_EQUAL_STRING(viaPrefix.c_str(), c.entries[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING(viaGnu.c_str(), c.entries[1].name.c_str());
  TEST_ASSERT_EQUAL_STRING("22", c.entries[1].data.c_str());
}

void test_bad_checksum() {
  std::string t = build({{"manifest.json", "{}"}, {"x", "y"}});
  t[1024 + 3] ^= 0x01;  // the second header's name: its checksum no longer matches
  Collect c;
  std::string err;
  TEST_ASSERT_FALSE(parse(t, c, 0, &err));
  TEST_ASSERT_TRUE(err.find("checksum") != std::string::npos);
  TEST_ASSERT_EQUAL_UINT32(1, c.entries.size());  // the first entry came through before
}

void test_traversal_refused() {
  for (const char *bad : {"../x", "a/../../x", "/etc/passwd", "C:/x", "a\\b", "..", "a/.."}) {
    // The writer doesn't judge names; the reader must.
    const std::string t = build({{"manifest.json", "{}"}, {bad, "evil"}});
    Collect c;
    std::string err;
    TEST_ASSERT_FALSE_MESSAGE(parse(t, c, 0, &err), bad);
    TEST_ASSERT_EQUAL_UINT32(1, c.entries.size());
    TEST_ASSERT_FALSE(err.empty());
  }
  TEST_ASSERT_TRUE(tar::Reader::checkName("a/b..c/d").empty());  // ".." only as a whole segment
  TEST_ASSERT_TRUE(tar::Reader::checkName("..a").empty());
  TEST_ASSERT_FALSE(tar::Reader::checkName("").empty());
}

void test_truncated() {
  const std::string t = build({{"a", pattern(2000)}});
  Collect c;
  std::string err;
  TEST_ASSERT_FALSE(parse(t.substr(0, 1500), c, 0, &err));
  TEST_ASSERT_TRUE(err.find("incomplete") != std::string::npos);
  // Without the end blocks but otherwise whole: accepted (some writers leave them out).
  Collect c2;
  TEST_ASSERT_TRUE(parse(t.substr(0, t.size() - 1024), c2));
  TEST_ASSERT_EQUAL_UINT32(1, c2.entries.size());
}

void test_handler_refuses() {
  const std::string t = build({{"a", "1"}, {"b", "2"}});
  Collect c;
  c.refuseName = "b";
  std::string err;
  TEST_ASSERT_FALSE(parse(t, c, 0, &err));
  TEST_ASSERT_EQUAL_UINT32(1, c.entries.size());
}

void test_writer_checks_sizes() {
  std::string out;
  tar::Writer w([&](const uint8_t *p, size_t n) {
    out.append((const char *)p, n);
    return true;
  });
  TEST_ASSERT_TRUE(w.file("a", 3));
  TEST_ASSERT_FALSE(w.data("abcd", 4));  // more than declared
  tar::Writer w2([&](const uint8_t *, size_t) { return true; });
  TEST_ASSERT_TRUE(w2.file("a", 3));
  TEST_ASSERT_TRUE(w2.data("ab", 2));
  TEST_ASSERT_FALSE(w2.end());  // short
  tar::Writer w3([&](const uint8_t *, size_t) { return false; });
  TEST_ASSERT_FALSE(w3.add("a", "x", 1));  // the sink failed
}

void check_fixture(const char *path, bool pax) {
  const std::string t = readFile(path);
  Collect c;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(parse(t, c, 100, &err), err.c_str());
  TEST_ASSERT_TRUE(c.ended);
  TEST_ASSERT_EQUAL_UINT32(pax ? 6 : 5, c.entries.size());
  TEST_ASSERT_EQUAL_STRING("manifest.json", c.entries[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"format\":1}", c.entries[0].data.c_str());
  TEST_ASSERT_EQUAL_STRING("images/", c.entries[1].name.c_str());
  TEST_ASSERT_EQUAL_CHAR('5', c.entries[1].type);
  const std::string sd = "images/sd/" + std::string(60, 'a') + "/" + std::string(60, 'b') + ".adf";
  TEST_ASSERT_EQUAL_STRING(sd.c_str(), c.entries[2].name.c_str());
  TEST_ASSERT_EQUAL_UINT32(768, c.entries[2].data.size());
  for (size_t i = 0; i < 768; i++) TEST_ASSERT_EQUAL_UINT8(i & 0xFF, (uint8_t)c.entries[2].data[i]);
  const std::string lbl = "labels/" + std::string(120, 'c') + ".jpg";
  TEST_ASSERT_EQUAL_STRING(lbl.c_str(), c.entries[3].name.c_str());
  TEST_ASSERT_TRUE(c.entries[3].data == std::string(1000, 'x'));
  if (pax) {
    TEST_ASSERT_EQUAL_STRING("images/internal/Caf\xc3\xa9/disk.adf", c.entries[4].name.c_str());
    TEST_ASSERT_EQUAL_STRING("pax", c.entries[4].data.c_str());
  }
  TEST_ASSERT_EQUAL_STRING("empty.txt", c.entries.back().name.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, c.entries.back().data.size());
}

void test_python_gnu_fixture() { check_fixture("test/test_tar/fixture.tar", false); }
void test_python_pax_fixture() { check_fixture("test/test_tar/fixture_pax.tar", true); }

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_round_trip);
  RUN_TEST(test_one_byte_at_a_time);
  RUN_TEST(test_long_names);
  RUN_TEST(test_bad_checksum);
  RUN_TEST(test_traversal_refused);
  RUN_TEST(test_truncated);
  RUN_TEST(test_handler_refuses);
  RUN_TEST(test_writer_checks_sizes);
  RUN_TEST(test_python_gnu_fixture);
  RUN_TEST(test_python_pax_fixture);
  return UNITY_END();
}
