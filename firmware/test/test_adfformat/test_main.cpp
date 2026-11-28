// Host unit tests for lib/AdfFormat: CRC32 and SHA-1 against known vectors, and incremental use.
// Run:  pio test -e native
#include <unity.h>

#include <string.h>

#include <string>
#include <vector>

#include "AdfDir.h"
#include "AdfFormat.h"
#include "BuiltinMedia.h"
#include "builtin_media.h"

void setUp() {}
void tearDown() {}

void test_crc32_vectors() {
  TEST_ASSERT_EQUAL_HEX32(0x00000000, adffmt::crc32("", 0));
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926, adffmt::crc32("123456789", 9));
  const char *fox = "The quick brown fox jumps over the lazy dog";
  TEST_ASSERT_EQUAL_HEX32(0x414FA339, adffmt::crc32(fox, strlen(fox)));
  TEST_ASSERT_EQUAL_STRING("414fa339", adffmt::crcHex(0x414FA339).c_str());
}

void test_crc32_incremental() {
  const char *s = "123456789";
  uint32_t c = 0;
  for (int i = 0; i < 9; i++) c = adffmt::crc32(s + i, 1, c);
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926, c);
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926, adffmt::crc32(s + 4, 5, adffmt::crc32(s, 4)));
}

static std::string sha(const std::string &s) {
  adffmt::Sha1 h;
  h.update(s.data(), s.size());
  return h.hex();
}

void test_sha1_vectors() {
  TEST_ASSERT_EQUAL_STRING("da39a3ee5e6b4b0d3255bfef95601890afd80709", sha("").c_str());
  TEST_ASSERT_EQUAL_STRING("a9993e364706816aba3e25717850c26c9cd0d89d", sha("abc").c_str());
  TEST_ASSERT_EQUAL_STRING("84983e441c3bd26ebaae4aa1f95129e5e54670f1",
                           sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").c_str());
  // A million 'a's, fed in uneven pieces (crosses block boundaries every way).
  adffmt::Sha1 h;
  std::string chunk(997, 'a');
  size_t left = 1000000;
  while (left) {
    const size_t n = left < chunk.size() ? left : chunk.size();
    h.update(chunk.data(), n);
    left -= n;
  }
  TEST_ASSERT_EQUAL_STRING("34aa973cd4c4daa4f61eeb2bdbad27316534016f", h.hex().c_str());
}

// The built-in TEST_A image hashed in 4 KB pieces equals the hash of the whole image at once.
void test_whole_image_in_pieces() {
  const BuiltinImage *bi = builtinFind(BUILTIN_IMAGES, BUILTIN_COUNT, "test_a.adf");
  TEST_ASSERT_NOT_NULL(bi);
  std::vector<uint8_t> all(bi->size);
  builtinRead(bi, 0, all.data(), bi->size);
  adffmt::Sha1 a, b;
  a.update(all.data(), all.size());
  uint32_t crc = 0;
  uint8_t buf[4096];
  for (uint32_t off = 0; off < bi->size; off += sizeof buf) {
    builtinRead(bi, off, buf, sizeof buf);
    b.update(buf, sizeof buf);
    crc = adffmt::crc32(buf, sizeof buf, crc);
  }
  TEST_ASSERT_EQUAL_STRING(a.hex().c_str(), b.hex().c_str());
  TEST_ASSERT_EQUAL_HEX32(adffmt::crc32(all.data(), all.size()), crc);
}

// ------------------------------------------------------------------ blank formatted disks
static bool readVec(void *ctx, uint32_t block, uint8_t *buf) {
  const std::vector<uint8_t> *v = (const std::vector<uint8_t> *)ctx;
  if ((block + 1) * 512 > v->size()) return false;
  memcpy(buf, v->data() + block * 512, 512);
  return true;
}

static uint32_t be32(const uint8_t *b, int i) {
  return (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
}

void test_format_dd_ffs() {
  std::vector<uint8_t> img(adffmt::DD_BYTES, 0xAA);
  TEST_ASSERT_EQUAL_STRING("", adffmt::formatAdf(img.data(), false, 1, "Saves", 1764300000).c_str());
  const adfdir::Info i = adfdir::read(readVec, &img, 1760);
  TEST_ASSERT_TRUE(i.dos);
  TEST_ASSERT_EQUAL_UINT8(1, i.dosFlags);
  TEST_ASSERT_TRUE_MESSAGE(i.ok, i.error.c_str());
  TEST_ASSERT_EQUAL_STRING("Saves", i.volume.c_str());
  TEST_ASSERT_TRUE(i.bitmapValid);
  TEST_ASSERT_EQUAL_UINT32(1760 - 2 - 2, i.freeBlocks);  // blocks 2..1759 less the root and the bitmap
  TEST_ASSERT_EQUAL(0, (int)i.entries.size());
  TEST_ASSERT_EQUAL_UINT32(0, i.badBlocks);
  // Boot block: "DOS\1", root 880, zero checksum (not bootable), zero body.
  TEST_ASSERT_EQUAL_HEX32(0x444F5301, be32(img.data(), 0));
  TEST_ASSERT_EQUAL_HEX32(0, be32(img.data(), 1));
  TEST_ASSERT_EQUAL_HEX32(880, be32(img.data(), 2));
  for (int k = 12; k < 1024; k++) TEST_ASSERT_EQUAL_HEX8(0, img[k]);
  // Everything outside the boot, root and bitmap blocks is zero (the 0xAA fill is gone).
  for (uint32_t b = 2; b < 1760; b++)
    if (b != 880 && b != 881)
      for (int k = 0; k < 512; k++) TEST_ASSERT_EQUAL_HEX8(0, img[b * 512 + k]);
}

void test_format_hd_ofs_intl() {
  std::vector<uint8_t> img(adffmt::HD_BYTES);
  TEST_ASSERT_EQUAL_STRING("", adffmt::formatAdf(img.data(), true, 2, "Äpfel Disk", 1764300000).c_str());
  const adfdir::Info i = adfdir::read(readVec, &img, 3520);
  TEST_ASSERT_TRUE_MESSAGE(i.ok, i.error.c_str());
  TEST_ASSERT_EQUAL_STRING("OFS-INTL", adfdir::dosTypeName(i.dosFlags));
  TEST_ASSERT_EQUAL_STRING("Äpfel Disk", adfdir::latin1ToUtf8(i.volume).c_str());
  TEST_ASSERT_TRUE(i.bitmapValid);
  TEST_ASSERT_EQUAL_UINT32(3520 - 2 - 2, i.freeBlocks);
  TEST_ASSERT_EQUAL_HEX32(1760, be32(img.data(), 2));
}

// The root block has the same layout as the reference TEST_A disk's (made by make_test_media.py,
// itself checked against real Amiga disks): every field but the dates, the name and the hash table.
void test_format_root_matches_reference() {
  const BuiltinImage *bi = builtinFind(BUILTIN_IMAGES, BUILTIN_COUNT, "test_a.adf");
  TEST_ASSERT_NOT_NULL(bi);
  uint8_t ref[512];
  builtinRead(bi, 880 * 512, ref, 512);
  std::vector<uint8_t> img(adffmt::DD_BYTES);
  TEST_ASSERT_EQUAL_STRING("", adffmt::formatAdf(img.data(), false, 0, "TEST_A", 0).c_str());
  const uint8_t *r = img.data() + 880 * 512;
  for (int l : {0, 1, 2, 3, 4, 78, 79, 80, 104, 116, 117, 124, 125, 126, 127})
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(be32(ref, l), be32(r, l), ("root long " + std::to_string(l)).c_str());
  uint8_t refBoot[12];
  builtinRead(bi, 0, refBoot, 12);
  TEST_ASSERT_EQUAL_MEMORY(refBoot, img.data(), 12);  // "DOS\0", checksum 0, root 880
}

void test_format_dates_and_names() {
  const adffmt::AmigaDate d = adffmt::amigaDate(252460800 + 86400 * 3 + 3600 * 2 + 61);
  TEST_ASSERT_EQUAL_UINT32(3, d.days);
  TEST_ASSERT_EQUAL_UINT32(121, d.mins);
  TEST_ASSERT_EQUAL_UINT32(50, d.ticks);
  TEST_ASSERT_EQUAL_UINT32(0, adffmt::amigaDate(0).days);
  std::string l;
  TEST_ASSERT_EQUAL_STRING("", adffmt::checkVolumeName("Workbench", &l).c_str());
  TEST_ASSERT_NOT_EQUAL(0, (int)adffmt::checkVolumeName("", &l).size());
  TEST_ASSERT_NOT_EQUAL(0, (int)adffmt::checkVolumeName("a:b", &l).size());
  TEST_ASSERT_NOT_EQUAL(0, (int)adffmt::checkVolumeName("a/b", &l).size());
  TEST_ASSERT_NOT_EQUAL(0, (int)adffmt::checkVolumeName("1234567890123456789012345678901", &l).size());
  TEST_ASSERT_EQUAL_STRING("", adffmt::checkVolumeName("123456789012345678901234567890", &l).c_str());
  TEST_ASSERT_NOT_EQUAL(0, (int)adffmt::checkVolumeName("\xE2\x82\xAC", &l).size());  // the euro sign isn't Latin-1
  TEST_ASSERT_NOT_EQUAL(0, (int)adffmt::checkVolumeName("a\tb", &l).size());
  uint8_t t = 9;
  TEST_ASSERT_TRUE(adffmt::parseDosType("ffs-intl", &t));
  TEST_ASSERT_EQUAL_UINT8(3, t);
  TEST_ASSERT_TRUE(adffmt::parseDosType("OFS", &t));
  TEST_ASSERT_EQUAL_UINT8(0, t);
  TEST_ASSERT_FALSE(adffmt::parseDosType("FFS-DC", &t));
  std::vector<uint8_t> img(adffmt::DD_BYTES);
  TEST_ASSERT_NOT_EQUAL(0, (int)adffmt::formatAdf(img.data(), false, 4, "x", 0).size());
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_crc32_vectors);
  RUN_TEST(test_crc32_incremental);
  RUN_TEST(test_sha1_vectors);
  RUN_TEST(test_whole_image_in_pieces);
  RUN_TEST(test_format_dd_ffs);
  RUN_TEST(test_format_hd_ofs_intl);
  RUN_TEST(test_format_root_matches_reference);
  RUN_TEST(test_format_dates_and_names);
  return UNITY_END();
}
