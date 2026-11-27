// Host unit tests for lib/AmigaMfm AdfDir: volume name, root directory and free space of an
// AmigaDOS disk (the console's `adf` command). Uses the built-in TEST_A disk.
// Run:  pio test -e native
#include <unity.h>

#include <stdint.h>
#include <string.h>

#include <vector>

#include "AdfDir.h"
#include "builtin_media.h"

void setUp() {}
void tearDown() {}

using Disk = std::vector<uint8_t>;
constexpr uint32_t DD_BLOCKS = 1760, ROOT = 880;

static Disk testA() {
  const BuiltinImage *bi = builtinFind(BUILTIN_IMAGES, BUILTIN_COUNT, "test_a.adf");
  Disk d(bi->size);
  builtinRead(bi, 0, d.data(), bi->size);
  return d;
}

static bool readBlock(void *ctx, uint32_t n, uint8_t *buf) {
  const Disk &d = *(const Disk *)ctx;
  if ((size_t)(n + 1) * 512 > d.size()) return false;
  memcpy(buf, &d[(size_t)n * 512], 512);
  return true;
}

static adfdir::Info info(Disk &d) { return adfdir::read(readBlock, &d, DD_BLOCKS); }

static uint8_t *blk(Disk &d, uint32_t n) { return &d[(size_t)n * 512]; }
static uint32_t get(const uint8_t *b, int i) {
  return (uint32_t)b[i * 4] << 24 | (uint32_t)b[i * 4 + 1] << 16 | (uint32_t)b[i * 4 + 2] << 8 | b[i * 4 + 3];
}
static void put(uint8_t *b, int i, uint32_t v) {
  b[i * 4] = v >> 24; b[i * 4 + 1] = v >> 16; b[i * 4 + 2] = v >> 8; b[i * 4 + 3] = v;
}
static void fixChecksum(uint8_t *b, int at = 5) {
  put(b, at, 0);
  uint32_t s = 0;
  for (int i = 0; i < 128; i++) s += get(b, i);
  put(b, at, (uint32_t)-s);
}
static void setName(uint8_t *b, const char *name) {
  b[432] = (uint8_t)strlen(name);
  memcpy(b + 433, name, strlen(name));
}

// Writes a header block (file or directory) at block n; chain = next entry in its hash chain.
static void addHeader(Disk &d, uint32_t n, const char *name, int32_t secType, uint32_t size, uint32_t chain) {
  uint8_t *b = blk(d, n);
  memset(b, 0, 512);
  put(b, 0, 2);
  put(b, 1, n);
  put(b, 81, size);
  put(b, 124, chain);
  put(b, 125, ROOT);
  put(b, 127, (uint32_t)secType);
  setName(b, name);
  fixChecksum(b);
}

void test_reads_test_a() {
  Disk d = testA();
  adfdir::Info i = info(d);
  TEST_ASSERT_TRUE(i.dos);
  TEST_ASSERT_EQUAL_UINT8(0, i.dosFlags);
  TEST_ASSERT_EQUAL_STRING("OFS", adfdir::dosTypeName(i.dosFlags));
  TEST_ASSERT_TRUE(i.ok);
  TEST_ASSERT_EQUAL_STRING("TEST_A", i.volume.c_str());
  TEST_ASSERT_EQUAL(1, (int)i.entries.size());
  TEST_ASSERT_EQUAL_STRING("README", i.entries[0].name.c_str());
  TEST_ASSERT_EQUAL(adfdir::Entry::File, i.entries[0].kind);
  TEST_ASSERT_EQUAL_UINT32(100, i.entries[0].size);
  TEST_ASSERT_TRUE(i.bitmapValid);
  TEST_ASSERT_EQUAL_UINT32(1754, i.freeBlocks);
  TEST_ASSERT_EQUAL_UINT32(0, i.badBlocks);
}

// Entries in empty hash slots and on a hash chain are all found, and listed by name.
void test_new_entries_chains_and_sorting() {
  Disk d = testA();
  uint8_t *root = blk(d, ROOT);
  addHeader(d, 1000, "zebra", -3, 1234, 0);
  addHeader(d, 1001, "Apple", 2, 0, 1000);  // chained to zebra
  addHeader(d, 1002, "mango", 2, 0, 0);
  put(root, 6 + 0, 1001);
  put(root, 6 + 71, 1002);
  setName(root, "RENAMED");
  fixChecksum(root);
  adfdir::Info i = info(d);
  TEST_ASSERT_TRUE(i.ok);
  TEST_ASSERT_EQUAL_STRING("RENAMED", i.volume.c_str());
  TEST_ASSERT_EQUAL(4, (int)i.entries.size());
  const char *want[] = {"Apple", "mango", "README", "zebra"};
  for (int k = 0; k < 4; k++) TEST_ASSERT_EQUAL_STRING(want[k], i.entries[k].name.c_str());
  TEST_ASSERT_EQUAL(adfdir::Entry::Dir, i.entries[0].kind);
  TEST_ASSERT_EQUAL(adfdir::Entry::File, i.entries[3].kind);
  TEST_ASSERT_EQUAL_UINT32(1234, i.entries[3].size);
  TEST_ASSERT_EQUAL_UINT32(0, i.badBlocks);
}

void test_not_dos_and_bad_root() {
  Disk d = testA();
  blk(d, 0)[0] = 0;  // e.g. a game's custom boot block
  adfdir::Info i = info(d);
  TEST_ASSERT_FALSE(i.dos);
  TEST_ASSERT_FALSE(i.ok);
  TEST_ASSERT_TRUE(i.error.find("not an AmigaDOS") != std::string::npos);

  d = testA();
  blk(d, ROOT)[433] ^= 1;  // name changed without fixing the checksum
  i = info(d);
  TEST_ASSERT_TRUE(i.dos);
  TEST_ASSERT_FALSE(i.ok);
  TEST_ASSERT_TRUE(i.error.find("checksum") != std::string::npos);

  d = testA();
  memset(blk(d, ROOT), 0, 512);
  i = info(d);
  TEST_ASSERT_FALSE(i.ok);
  TEST_ASSERT_TRUE(i.error.find("no root block") != std::string::npos);
}

// The cheap volume-name read used by the drive's live state, and the Latin-1 conversion.
void test_volume_name_only() {
  Disk d = testA();
  std::string n;
  TEST_ASSERT_TRUE(adfdir::volumeName(readBlock, &d, DD_BLOCKS, n));
  TEST_ASSERT_EQUAL_STRING("TEST_A", n.c_str());
  setName(blk(d, ROOT), "Caf\xe9");
  fixChecksum(blk(d, ROOT));
  TEST_ASSERT_TRUE(adfdir::volumeName(readBlock, &d, DD_BLOCKS, n));
  TEST_ASSERT_EQUAL_STRING("Caf\xc3\xa9", adfdir::latin1ToUtf8(n).c_str());
  blk(d, ROOT)[433] ^= 1;  // checksum now wrong
  TEST_ASSERT_FALSE(adfdir::volumeName(readBlock, &d, DD_BLOCKS, n));
  TEST_ASSERT_TRUE(n.empty());
  TEST_ASSERT_FALSE(adfdir::volumeName(readBlock, &d, 2, n));
}

void test_damaged_entries_are_counted_not_fatal() {
  Disk d = testA();
  uint8_t *root = blk(d, ROOT);
  addHeader(d, 1000, "loop", -3, 1, 1000);  // chain points at itself
  addHeader(d, 1001, "bad", -3, 1, 0);
  blk(d, 1001)[433] ^= 1;                    // checksum now wrong
  put(root, 6 + 0, 1000);
  put(root, 6 + 1, 1001);
  put(root, 6 + 2, 5000);                    // off the disk
  fixChecksum(root);
  adfdir::Info i = info(d);
  TEST_ASSERT_TRUE(i.ok);
  TEST_ASSERT_EQUAL(3, (int)i.entries.size());  // README, loop (once), bad (flagged)
  TEST_ASSERT_EQUAL_UINT32(3, i.badBlocks);     // the loop, the checksum, the bad pointer
  bool flagged = false;
  for (const adfdir::Entry &e : i.entries) flagged |= e.badChecksum;
  TEST_ASSERT_TRUE(flagged);
}

void test_bitmap_counts_and_validity() {
  Disk d = testA();
  const uint32_t bm = get(blk(d, ROOT), 79);
  uint8_t *b = blk(d, bm);
  put(b, 1, get(b, 1) & ~0xFu);  // blocks 2..5 marked used (were free)
  fixChecksum(b, 0);
  adfdir::Info i = info(d);
  TEST_ASSERT_TRUE(i.bitmapValid);
  TEST_ASSERT_EQUAL_UINT32(1750, i.freeBlocks);

  b[100] ^= 1;  // bitmap checksum broken
  i = info(d);
  TEST_ASSERT_TRUE(i.ok);
  TEST_ASSERT_FALSE(i.bitmapValid);
  TEST_ASSERT_EQUAL_UINT32(0, i.freeBlocks);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_reads_test_a);
  RUN_TEST(test_new_entries_chains_and_sorting);
  RUN_TEST(test_not_dos_and_bad_root);
  RUN_TEST(test_volume_name_only);
  RUN_TEST(test_damaged_entries_are_counted_not_fatal);
  RUN_TEST(test_bitmap_counts_and_validity);
  return UNITY_END();
}
