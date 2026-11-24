// Host unit tests for the built-in test disks (lib/BuiltinMedia + generated include/builtin_media.h).
// Run:  pio test -e native
#include <unity.h>

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "builtin_media.h"

void setUp() {}
void tearDown() {}

void test_builtin_adf_volume_names() {
  const char *names[] = {"test_a.adf", "test_b.adf", "test_c.adf", "test_d.adf"};
  const char *vols[] = {"TEST_A", "TEST_B", "TEST_C", "TEST_D"};
  for (int i = 0; i < 4; i++) {
    const BuiltinImage *bi = builtinFind(BUILTIN_IMAGES, BUILTIN_COUNT, names[i]);
    TEST_ASSERT_NOT_NULL(bi);
    TEST_ASSERT_EQUAL_UINT32(901120, bi->size);
    uint8_t root[512];
    builtinRead(bi, 880 * 512, root, 512);  // OFS root block
    TEST_ASSERT_EQUAL_UINT8(6, root[432]);  // name length
    TEST_ASSERT_EQUAL_MEMORY(vols[i], &root[433], 6);
  }
  TEST_ASSERT_NULL(builtinFind(BUILTIN_IMAGES, BUILTIN_COUNT, "nope.adf"));
}

void test_builtin_read_chunking_is_consistent() {
  const BuiltinImage *bi = &BUILTIN_IMAGES[0];
  std::vector<uint8_t> whole(bi->size), parts(bi->size);
  builtinRead(bi, 0, whole.data(), bi->size);
  for (uint32_t off = 0; off < bi->size; off += 37)
    builtinRead(bi, off, &parts[off], std::min<uint32_t>(37, bi->size - off));
  TEST_ASSERT_EQUAL_MEMORY(whole.data(), parts.data(), bi->size);
  TEST_ASSERT_EQUAL_MEMORY("DOS", whole.data(), 3);  // OFS boot block
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_builtin_adf_volume_names);
  RUN_TEST(test_builtin_read_chunking_is_consistent);
  return UNITY_END();
}
