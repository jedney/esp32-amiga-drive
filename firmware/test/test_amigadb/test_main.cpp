// Host unit tests for lib/AmigaDb, the catalogue reader, against the real build/amigadb.bin:
// CRC lookup, IDs, the search tiers, images and URLs, damaged files, and the ASCII fold.
// Build the file first:  python tools/build_amigadb.py   (idf.py build does it too)
// Run:  pio test -e native
#include <ArduinoJson.h>
#include <unity.h>

#include <stdio.h>
#include <string.h>

#include <set>
#include <string>
#include <vector>

#include "AmigaDb.h"

using namespace amigadb;

static std::vector<uint8_t> file;
static Db db;

void setUp() {}
void tearDown() {}

static bool readFile(const char *path, std::vector<uint8_t> &out) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.resize(n > 0 ? (size_t)n : 0);
  bool ok = n > 0 && fread(out.data(), 1, out.size(), f) == out.size();
  fclose(f);
  return ok;
}

static std::string name(uint16_t rec) {
  Entry e;
  return db.get(rec, e) ? e.name : "";
}

static std::vector<std::string> searchNames(const char *q, size_t max = 50) {
  uint16_t recs[MAX_SEARCH];
  size_t n = db.search(q, recs, max);
  std::vector<std::string> out;
  for (size_t i = 0; i < n; i++) out.push_back(name(recs[i]));
  return out;
}

static bool contains(const std::vector<std::string> &v, const char *s) {
  for (auto &x : v)
    if (x == s) return true;
  return false;
}

static uint16_t recOf(const char *id) {
  uint16_t r = 0xFFFF;
  TEST_ASSERT_TRUE_MESSAGE(db.findId(id, r), id);
  return r;
}

void test_file_present() {
  TEST_ASSERT_TRUE_MESSAGE(!file.empty(), "build/amigadb.bin is missing. Build it first: python tools/build_amigadb.py");
  TEST_ASSERT_EQUAL(Status::Ok, db.open(file.data(), file.size()));
  TEST_ASSERT_EQUAL_UINT32(38846, db.count());
  TEST_ASSERT_EQUAL_UINT32(50843, db.diskCount());
  TEST_ASSERT_EQUAL_UINT32(18612, db.imageCount());
  TEST_ASSERT_EQUAL_UINT32(8933, db.publisherCount());
  TEST_ASSERT_EQUAL(Status::Ok, db.verifyCrc());
}

void test_lookup_deluxe_paint() {
  const uint32_t crcs[4] = {0x62746b9f, 0xc826cbe4, 0x74bced4d, 0x3cb7b52f};
  for (int i = 0; i < 4; i++) {
    Hit h[8];
    TEST_ASSERT_EQUAL(1, db.lookupCrc(crcs[i], h, 8));
    TEST_ASSERT_EQUAL_STRING("Deluxe Paint V v5.2", name(h[0].rec).c_str());
    TEST_ASSERT_EQUAL(i + 1, h[0].disk);
    TEST_ASSERT_EQUAL(4, h[0].of);
  }
  Hit h[4];
  TEST_ASSERT_EQUAL(0, db.lookupCrc(0x12345678, h, 4));
  TEST_ASSERT_EQUAL(0, db.lookupCrc(0, h, 4));
  TEST_ASSERT_EQUAL(0, db.lookupCrc(0xFFFFFFFF, h, 4));
}

void test_lookup_pack() {
  Hit h[16];
  size_t n = db.lookupCrc(0x000ec473, h, 16);  // the converter's summary names this one
  TEST_ASSERT_GREATER_THAN(1, n);
  std::set<uint16_t> recs;
  for (size_t i = 0; i < n; i++) recs.insert(h[i].rec);
  TEST_ASSERT_EQUAL(n, recs.size());
  TEST_ASSERT_TRUE(recs.count(recOf("123043")) && recs.count(recOf("158359")));
  TEST_ASSERT_EQUAL(1, db.lookupCrc(0x000ec473, h, 1));  // max respected
}

void test_worms() {
  uint16_t r = recOf("130819");
  Entry e;
  TEST_ASSERT_TRUE(db.get(r, e));
  TEST_ASSERT_EQUAL_STRING("Worms", e.name);
  TEST_ASSERT_EQUAL_STRING("130819", e.id);
  TEST_ASSERT_EQUAL(1995, e.year);
  TEST_ASSERT_EQUAL_STRING("Ocean Software", e.publisher);
  TEST_ASSERT_EQUAL_STRING("Game", typeName(e.type));
  TEST_ASSERT_EQUAL(5, e.discCount);
  Disk d[8];
  TEST_ASSERT_EQUAL(5, db.disks(r, d, 8));
  // By disk number, then CRC: three single-disk hashes, then disks 1 and 2 of 2.
  TEST_ASSERT_EQUAL_HEX32(0x0e294467, d[0].crc);
  TEST_ASSERT_EQUAL(1, d[0].disk);
  TEST_ASSERT_EQUAL(0, d[0].of);
  TEST_ASSERT_EQUAL_HEX32(0xd6da249d, d[3].crc);
  TEST_ASSERT_EQUAL(2, d[3].of);
  TEST_ASSERT_EQUAL_HEX32(0x6c46e96b, d[4].crc);
  TEST_ASSERT_EQUAL(2, d[4].disk);
  TEST_ASSERT_EQUAL(2, db.disks(r, d, 2));
  char buf[200];
  TEST_ASSERT_EQUAL_STRING("https://en.wikipedia.org/wiki/Worms_(1995_video_game)", db.url(r, buf, sizeof buf));
  TEST_ASSERT_NULL(db.url(r, buf, 20));  // too small
  Image im[16];
  size_t n = db.images(r, im, 16);
  TEST_ASSERT_EQUAL(5, n);
  bool fanart = false;
  for (size_t i = 0; i < n; i++)
    if (!strcmp(im[i].file, "f6f36eaa-d1bc-463c-a124-5aa898bd4c4c.png")) {
      fanart = true;
      TEST_ASSERT_EQUAL_STRING("Fanart", imageKindName(im[i].kind));
      TEST_ASSERT_EQUAL(0, im[i].region);
    }
  TEST_ASSERT_TRUE(fanart);
  TEST_ASSERT_EQUAL_STRING("Logo", imageKindName(im[0].kind));  // kinds in order
  TEST_ASSERT_EQUAL_STRING("Disc", imageKindName(im[2].kind));
  TEST_ASSERT_EQUAL_STRING("Europe", regionName(im[2].region));
  TEST_ASSERT_EQUAL_STRING("EU", regionCode(im[2].region));
}

void test_image_r2_jpg_region() {
  Image im[4];
  TEST_ASSERT_EQUAL(1, db.images(recOf("214896"), im, 4));  // Adam is Me
  TEST_ASSERT_EQUAL_STRING("r2_9ddcf5fc-ba85-4a82-9b42-52c165d44ba3.jpg", im[0].file);
  TEST_ASSERT_EQUAL_STRING("Screenshot", imageKindName(im[0].kind));
  TEST_ASSERT_EQUAL_STRING("WW", regionCode(im[0].region));
  TEST_ASSERT_EQUAL_STRING("World", regionName(im[0].region));
}

void test_url_without_prefix_flag() {
  char buf[200];
  TEST_ASSERT_EQUAL_STRING("https://it.wikipedia.org/wiki/1000_Miglia_(videogioco)", db.url(recOf("33164"), buf, sizeof buf));
  TEST_ASSERT_NULL(db.url(recOf("deluxe-paint-v-v5-2"), buf, sizeof buf));  // none
}

void test_find_id() {
  TEST_ASSERT_EQUAL_STRING("Deluxe Paint V v5.2", name(recOf("deluxe-paint-v-v5-2")).c_str());
  TEST_ASSERT_EQUAL_STRING("1941", name(recOf("1941")).c_str());  // an all-digit slug
  TEST_ASSERT_EQUAL_STRING("$623", name(recOf("623")).c_str());
  TEST_ASSERT_EQUAL_STRING("Svar På Tal", name(recOf("424712")).c_str());
  uint16_t r;
  TEST_ASSERT_FALSE(db.findId("no-such-title", r));
  TEST_ASSERT_FALSE(db.findId("", r));
  TEST_ASSERT_FALSE(db.findId("13081", r));
}

void test_search_space_harrier() {
  auto v = searchNames("space harrier");
  TEST_ASSERT_TRUE(contains(v, "Space Harrier"));
  TEST_ASSERT_TRUE(contains(v, "Space Harrier: Return to the Fantasy Zone"));
  TEST_ASSERT_EQUAL_STRING("Space Harrier", v[0].c_str());  // the shortest key sorts first
  // Unfolded input is folded on the device.
  TEST_ASSERT_TRUE(contains(searchNames("  SPACE   Harrier! "), "Space Harrier"));
}

void test_search_svar_pa_tal() {
  uint16_t recs[MAX_SEARCH];
  size_t n = db.search("svar pa tal", recs, 10);
  TEST_ASSERT_GREATER_THAN(0, n);
  Entry e;
  db.get(recs[0], e);
  TEST_ASSERT_EQUAL_STRING("424712", e.id);
}

void test_search_accents() {
  // Names with å, é and ö, found by their plain-letter queries.
  struct {
    const char *query, *name;
  } cases[] = {{"harald hardtand", "Harald Hårdtand: Kampen om de rene tænder"},
               {"jagten pa bubbers", "Jagten på Bubbers Badekar"},
               {"amiwale", "Amiwalé"},
               {"malediction", "Astate: La Malédiction des Templiers"},
               {"bord", "Börd"},
               {"knapp jorgen", "Knäpp Jörgen i Köket"},
               {"lowen", "Die Stadt der Löwen"}};
  for (auto &c : cases) TEST_ASSERT_TRUE_MESSAGE(contains(searchNames(c.query), c.name), c.query);
}

void test_search_tiers() {
  for (const char *q : {"lem", "the", "spa", "ing", "atom"}) {
    uint16_t recs[MAX_SEARCH];
    size_t n = db.search(q, recs, 50);
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, n, q);
    int last = 1;
    std::string lastKey;
    std::set<uint16_t> seen;
    size_t qn = strlen(q);
    for (size_t i = 0; i < n; i++) {
      TEST_ASSERT_TRUE_MESSAGE(seen.insert(recs[i]).second, "duplicate");
      std::string k = db.key(recs[i]);
      int tier = k.compare(0, qn, q) == 0 ? 1 : (k.find(std::string(" ") + q) != std::string::npos ? 2 : 3);
      if (tier == 3) TEST_ASSERT_TRUE(k.find(q) != std::string::npos);
      TEST_ASSERT_TRUE_MESSAGE(tier >= last, q);  // prefix, then word start, then substring
      if (tier == last) TEST_ASSERT_TRUE_MESSAGE(lastKey <= k, q);  // by key within a tier
      last = tier;
      lastKey = k;
    }
  }
  // "lem": "Lemmings" first (prefix); a word-start hit like "... lemmings ..." later.
  uint16_t recs[MAX_SEARCH];
  TEST_ASSERT_EQUAL(5, db.search("lem", recs, 5));  // max respected
  TEST_ASSERT_EQUAL(MAX_SEARCH, db.search("a", recs, 1000));
  // "zzz" exists only inside words: tier 3 only.
  auto z = searchNames("zzz");
  TEST_ASSERT_GREATER_THAN(0, z.size());
}

void test_search_word_and_substring() {
  auto v = searchNames("harrier");  // no title starts with it: word starts
  TEST_ASSERT_TRUE(contains(v, "Space Harrier"));
  auto s = searchNames("arrier");  // inside a word only
  TEST_ASSERT_TRUE(contains(s, "Space Harrier"));
}

void test_search_short_and_empty() {
  uint16_t recs[MAX_SEARCH];
  TEST_ASSERT_EQUAL(0, db.search("", recs, 10));
  TEST_ASSERT_EQUAL(0, db.search("  !! ", recs, 10));
  TEST_ASSERT_EQUAL(0, db.search(nullptr, recs, 10));
  size_t n = db.search("q", recs, 50);  // one character: name starts only
  for (size_t i = 0; i < n; i++) TEST_ASSERT_EQUAL('q', db.key(recs[i])[0]);
  TEST_ASSERT_EQUAL(0, db.search("qqqqqqqqqqqqq", recs, 10));
}

void test_near_duplicates() {
  auto v = searchNames("atoms");
  TEST_ASSERT_TRUE(contains(v, "Atoms"));
  TEST_ASSERT_TRUE(contains(v, "Atoms!"));
}

void test_fold() {
  char out[64];
  TEST_ASSERT_EQUAL(13, fold("  Space-HARRIER!! ", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("space harrier", out);
  fold("space harrier", out, sizeof out);
  TEST_ASSERT_EQUAL_STRING("space harrier", out);  // idempotent
  fold("svar p\xc3\xa5 tal", out, sizeof out);       // bytes >= 0x80 are separators
  TEST_ASSERT_EQUAL_STRING("svar p tal", out);
  TEST_ASSERT_EQUAL(0, fold("", out, sizeof out));
  TEST_ASSERT_EQUAL(0, fold(nullptr, out, sizeof out));
  TEST_ASSERT_EQUAL(4, fold("abcdefgh", out, 5));  // truncated, still NUL-terminated
  TEST_ASSERT_EQUAL_STRING("abcd", out);
  TEST_ASSERT_EQUAL(1, fold("a bcd", out, 3));       // no trailing space after a cut
  TEST_ASSERT_EQUAL_STRING("a", out);
}

void test_fold_vectors() {
  std::vector<uint8_t> txt;
  TEST_ASSERT_TRUE_MESSAGE(readFile("catalogue/fold-vectors.json", txt), "catalogue/fold-vectors.json missing");
  JsonDocument doc;
  TEST_ASSERT_FALSE(deserializeJson(doc, (const char *)txt.data(), txt.size()));
  int ascii = 0;
  for (JsonArray pair : doc.as<JsonArray>()) {
    const char *n = pair[0], *k = pair[1];
    bool isAscii = true;
    for (const char *p = n; *p; p++)
      if ((unsigned char)*p >= 0x80) isAscii = false;
    if (!isAscii) continue;
    char out[160];
    fold(n, out, sizeof out);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(k, out, n);
    ascii++;
  }
  TEST_ASSERT_EQUAL(50, ascii);
}

void test_every_key_folded() {
  // Every stored key is already folded (the browser's fold and the device's agree on it).
  char out[160];
  for (uint16_t r = 0; r < db.count(); r++) {
    const char *k = db.key(r);
    fold(k, out, sizeof out);
    if (strcmp(k, out)) TEST_FAIL_MESSAGE(k);
  }
}

static Status openCopy(std::vector<uint8_t> v, size_t len = SIZE_MAX) {
  Db d;
  Status s = d.open(v.data(), len == SIZE_MAX ? v.size() : len);
  if (s == Status::Ok) s = d.verifyCrc();
  return s;
}

void test_corruption() {
  TEST_ASSERT_EQUAL(Status::TooSmall, openCopy(file, 10));
  TEST_ASSERT_EQUAL(Status::BadSize, openCopy(file, file.size() - 1));  // truncated
  auto v = file;
  v[0] = 'X';
  TEST_ASSERT_EQUAL(Status::BadMagic, openCopy(v));
  v = file;
  v[4] = 2;
  TEST_ASSERT_EQUAL(Status::BadVersion, openCopy(v));
  v = file;
  uint32_t big = (uint32_t)file.size();  // the first section's length runs past the end
  memcpy(&v[64 + 8], &big, 4);
  TEST_ASSERT_EQUAL(Status::BadSections, openCopy(v));
  v = file;
  uint32_t odd = 65;  // a misaligned offset
  memcpy(&v[64 + 4], &odd, 4);
  TEST_ASSERT_EQUAL(Status::BadSections, openCopy(v));
  v = file;
  v[file.size() / 2] ^= 0x04;  // a flipped bit
  TEST_ASSERT_EQUAL(Status::BadCrc, openCopy(v));
  v = file;
  v[200000] ^= 0x80;
  TEST_ASSERT_EQUAL(Status::BadCrc, openCopy(v));
  // A closed (failed) Db answers nothing and doesn't crash.
  Db d;
  d.open(v.data(), 10);
  uint16_t recs[4];
  Hit h[4];
  Entry e;
  uint16_t r;
  char buf[64];
  TEST_ASSERT_EQUAL(0, d.search("worms", recs, 4));
  TEST_ASSERT_EQUAL(0, d.lookupCrc(0xc826cbe4, h, 4));
  TEST_ASSERT_FALSE(d.get(0, e));
  TEST_ASSERT_FALSE(d.findId("130819", r));
  TEST_ASSERT_NULL(d.url(0, buf, sizeof buf));
}

void test_keys_copy_same_results() {
  // The drive can search a copy of the keys in PSRAM: the results must be identical.
  size_t n = 0;
  const uint8_t *k = db.keysSection(&n);
  TEST_ASSERT_NOT_NULL(k);
  TEST_ASSERT_GREATER_THAN(700000, n);
  std::vector<char> copy((const char *)k, (const char *)k + n);
  Db c;
  TEST_ASSERT_EQUAL(Status::Ok, c.open(file.data(), file.size()));
  c.useKeys(copy.data());
  for (const char *q : {"lem", "space harrier", "ing", "zzz", "a", "svar pa tal"}) {
    uint16_t a[MAX_SEARCH], b[MAX_SEARCH];
    size_t na = db.search(q, a, 50), nb = c.search(q, b, 50);
    TEST_ASSERT_EQUAL_MESSAGE(na, nb, q);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(a, b, na * sizeof a[0], q);
  }
  copy[0] = 'X';  // proves the copy is what's read
  TEST_ASSERT_EQUAL('X', c.key(0)[0]);  // record 0's key starts the section
}

void test_bad_record_numbers() {
  Entry e;
  Disk d[4];
  Image im[4];
  char buf[64];
  TEST_ASSERT_FALSE(db.get(60000, e));
  TEST_ASSERT_EQUAL(0, db.disks(60000, d, 4));
  TEST_ASSERT_EQUAL(0, db.images(60000, im, 4));
  TEST_ASSERT_NULL(db.url(60000, buf, sizeof buf));
  TEST_ASSERT_NULL(db.key(60000));
}

int main(int, char **) {
  if (!readFile("build/amigadb.bin", file)) file.clear();
  UNITY_BEGIN();
  RUN_TEST(test_file_present);
  if (db.isOpen()) {
    RUN_TEST(test_lookup_deluxe_paint);
    RUN_TEST(test_lookup_pack);
    RUN_TEST(test_worms);
    RUN_TEST(test_image_r2_jpg_region);
    RUN_TEST(test_url_without_prefix_flag);
    RUN_TEST(test_find_id);
    RUN_TEST(test_search_space_harrier);
    RUN_TEST(test_search_svar_pa_tal);
    RUN_TEST(test_search_accents);
    RUN_TEST(test_search_tiers);
    RUN_TEST(test_search_word_and_substring);
    RUN_TEST(test_search_short_and_empty);
    RUN_TEST(test_near_duplicates);
    RUN_TEST(test_every_key_folded);
    RUN_TEST(test_corruption);
    RUN_TEST(test_bad_record_numbers);
    RUN_TEST(test_keys_copy_same_results);
  }
  RUN_TEST(test_fold);
  RUN_TEST(test_fold_vectors);
  return UNITY_END();
}
