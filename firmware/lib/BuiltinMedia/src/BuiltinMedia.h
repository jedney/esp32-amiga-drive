// BuiltinMedia.h - disk images compiled into the firmware as sparse 512-byte blocks.
// The image data itself is generated into include/builtin_media.h by tools/make_test_media.py.
#pragma once
#include <stdint.h>
#include <string.h>

struct BuiltinImage {
  const char     *name;     // e.g. "test_a.adf"
  uint32_t        size;     // full image size in bytes
  uint16_t        nblocks;  // number of stored (non-zero) 512-byte blocks
  const uint16_t *idx;      // block numbers of the stored blocks, ascending
  const uint8_t  *data;     // nblocks * 512 bytes
};

// Copies bytes [off, off+len) of the image into buf. Blocks that are not stored read as zero.
inline void builtinRead(const BuiltinImage *bi, uint32_t off, uint8_t *buf, uint32_t len) {
  memset(buf, 0, len);
  uint32_t end = off + len;
  for (uint16_t k = 0; k < bi->nblocks; k++) {
    uint32_t bs = (uint32_t)bi->idx[k] * 512, be = bs + 512;
    if (be <= off || bs >= end) continue;
    uint32_t from = bs > off ? bs : off;
    uint32_t to = be < end ? be : end;
    memcpy(buf + (from - off), bi->data + (uint32_t)k * 512 + (from - bs), to - from);
  }
}

inline const BuiltinImage *builtinFind(const BuiltinImage *list, int count, const char *name) {
  for (int i = 0; i < count; i++)
    if (strcmp(list[i].name, name) == 0) return &list[i];
  return nullptr;
}
