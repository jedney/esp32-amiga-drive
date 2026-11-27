// Host unit tests for lib/AdfFormat: CRC32 and SHA-1 against known vectors, and incremental use.
// Run:  pio test -e native
#include <unity.h>

#include <string.h>

#include <string>
#include <vector>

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

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_crc32_vectors);
  RUN_TEST(test_crc32_incremental);
  RUN_TEST(test_sha1_vectors);
  RUN_TEST(test_whole_image_in_pieces);
  return UNITY_END();
}
