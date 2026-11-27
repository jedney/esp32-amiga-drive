// AdfDir.h - reads an AmigaDOS (OFS/FFS) disk's volume name, free space and root directory,
// so the console can check what the Amiga wrote without a PC. Plain C++17, no ESP-IDF
// dependencies.
//
// Layout (512-byte blocks): block 0-1 boot block ("DOS" + flags), root block in the middle of
// the disk (880 on DD, 1760 on HD). Header blocks: long 0 = type (2), long 5 = checksum (all
// longs sum to 0), longs 6.. = hash table, long 124 = hash chain, long 127 = secondary type,
// byte 432 = name (BCPL string). Root: long 78 = bitmap valid (-1), longs 79..103 = bitmap
// blocks; bitmap block: long 0 = checksum, then one bit per block from block 2, 1 = free.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace adfdir {

constexpr uint32_t BLOCK = 512;

// Reads block n (512 bytes) into buf. Returns false if it can't.
using ReadBlock = bool (*)(void *ctx, uint32_t block, uint8_t *buf);

struct Entry {
  std::string name;
  enum Kind { File, Dir, Link, Other } kind = Other;
  uint32_t size = 0;   // bytes (files)
  uint32_t block = 0;  // header block
  bool badChecksum = false;
};

struct Info {
  bool dos = false;       // boot block says "DOS"
  uint8_t dosFlags = 0;   // boot block byte 3: bit 0 FFS, bit 1 international, bit 2 dircache
  bool ok = false;        // a valid root block was found (volume and entries are filled in)
  std::string error;      // why not, if !ok
  std::string volume;
  uint32_t totalBlocks = 0;
  bool bitmapValid = false;
  uint32_t freeBlocks = 0;  // from the bitmap, if bitmapValid
  std::vector<Entry> entries;  // root directory, sorted by name (case-insensitive)
  uint32_t badBlocks = 0;      // checksum errors and broken links found while reading
};

// totalBlocks: 1760 (DD) or 3520 (HD).
Info read(ReadBlock rb, void *ctx, uint32_t totalBlocks);

// "OFS", "FFS", "OFS-INTL", "FFS-INTL", "OFS-DC", "FFS-DC" (dircache), or "?".
const char *dosTypeName(uint8_t flags);

// The volume name only: one block read (the root block), so it is cheap enough to poll.
// False (and `name` empty) when the root block is missing or its checksum is wrong.
bool volumeName(ReadBlock rb, void *ctx, uint32_t totalBlocks, std::string &name);

// Amiga names are Latin-1; JSON and terminals want UTF-8.
std::string latin1ToUtf8(const std::string &s);

}  // namespace adfdir
