// AdfDir.cpp - see AdfDir.h.
#include "AdfDir.h"

#include <algorithm>
#include <cctype>

namespace adfdir {

namespace {

constexpr int32_t T_HEADER = 2;
constexpr int32_t ST_ROOT = 1, ST_USERDIR = 2, ST_SOFTLINK = 3, ST_LINKDIR = 4, ST_FILE = -3,
                  ST_LINKFILE = -4;
constexpr int HT_FIRST = 6, HT_MAX = 72;   // hash table: longs 6..77 for 512-byte blocks
constexpr int L_HT_SIZE = 3, L_CHAIN = 124, L_SECTYPE = 127, L_FILESIZE = 81;
constexpr int L_BM_FLAG = 78, L_BM_PAGES = 79, BM_PAGES = 25;
constexpr int NAME_OFF = 432, NAME_MAX = 30;

uint32_t be32(const uint8_t *b, int i) {
  const uint8_t *p = b + i * 4;
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

bool sumIsZero(const uint8_t *b) {
  uint32_t s = 0;
  for (int i = 0; i < 128; i++) s += be32(b, i);
  return s == 0;
}

std::string bcplName(const uint8_t *b) {
  int n = b[NAME_OFF];
  if (n > NAME_MAX) n = NAME_MAX;
  return std::string((const char *)b + NAME_OFF + 1, (size_t)n);
}

bool lessNoCase(const Entry &a, const Entry &b) {
  return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(),
                                      [](char x, char y) {
                                        return std::tolower((unsigned char)x) < std::tolower((unsigned char)y);
                                      });
}

}  // namespace

const char *dosTypeName(uint8_t flags) {
  static const char *const N[] = {"OFS", "FFS", "OFS-INTL", "FFS-INTL", "OFS-DC", "FFS-DC"};
  return flags < 6 ? N[flags] : "?";
}

Info read(ReadBlock rb, void *ctx, uint32_t totalBlocks) {
  Info info;
  info.totalBlocks = totalBlocks;
  uint8_t b[BLOCK];
  if (totalBlocks < 4 || !rb(ctx, 0, b)) {
    info.error = "cannot read the boot block";
    return info;
  }
  info.dos = b[0] == 'D' && b[1] == 'O' && b[2] == 'S';
  info.dosFlags = b[3];
  if (!info.dos) {
    info.error = "not an AmigaDOS disk (no \"DOS\" boot block)";
    return info;
  }

  const uint32_t root = totalBlocks / 2;
  if (!rb(ctx, root, b)) {
    info.error = "cannot read the root block";
    return info;
  }
  if ((int32_t)be32(b, 0) != T_HEADER || (int32_t)be32(b, L_SECTYPE) != ST_ROOT) {
    info.error = "no root block (block " + std::to_string(root) + ")";
    return info;
  }
  if (!sumIsZero(b)) {
    info.error = "root block checksum error";
    return info;
  }
  info.ok = true;
  info.volume = bcplName(b);

  int htSize = (int)be32(b, L_HT_SIZE);
  if (htSize <= 0 || htSize > HT_MAX) htSize = HT_MAX;
  std::vector<uint32_t> heads;
  for (int i = 0; i < htSize; i++)
    if (be32(b, HT_FIRST + i)) heads.push_back(be32(b, HT_FIRST + i));

  // Bitmap (read before the root buffer is reused).
  const bool bmFlag = (int32_t)be32(b, L_BM_FLAG) == -1;
  std::vector<uint32_t> pages;
  for (int i = 0; i < BM_PAGES; i++)
    if (be32(b, L_BM_PAGES + i)) pages.push_back(be32(b, L_BM_PAGES + i));

  // Root directory: every hash slot's chain. A chain that leaves the disk, revisits a block or
  // reaches a non-header block counts as a bad block and ends there.
  std::vector<bool> seen(totalBlocks, false);
  for (uint32_t h : heads) {
    for (uint32_t n = h; n; ) {
      if (n < 2 || n >= totalBlocks || seen[n] || !rb(ctx, n, b) || (int32_t)be32(b, 0) != T_HEADER) {
        info.badBlocks++;
        break;
      }
      seen[n] = true;
      Entry e;
      e.block = n;
      e.name = bcplName(b);
      e.badChecksum = !sumIsZero(b);
      if (e.badChecksum) info.badBlocks++;
      const int32_t st = (int32_t)be32(b, L_SECTYPE);
      if (st == ST_FILE) {
        e.kind = Entry::File;
        e.size = be32(b, L_FILESIZE);
      } else if (st == ST_USERDIR) {
        e.kind = Entry::Dir;
      } else if (st == ST_SOFTLINK || st == ST_LINKDIR || st == ST_LINKFILE) {
        e.kind = Entry::Link;
      }
      info.entries.push_back(e);
      n = be32(b, L_CHAIN);
    }
  }
  std::sort(info.entries.begin(), info.entries.end(), lessNoCase);

  // Free blocks: one bit per block from block 2.
  if (bmFlag && !pages.empty()) {
    info.bitmapValid = true;
    uint32_t blockNr = 2;
    for (uint32_t p : pages) {
      if (p < 2 || p >= totalBlocks || !rb(ctx, p, b) || !sumIsZero(b)) {
        info.bitmapValid = false;
        info.badBlocks++;
        break;
      }
      for (int i = 1; i < 128 && blockNr < totalBlocks; i++) {
        const uint32_t w = be32(b, i);
        for (int bit = 0; bit < 32 && blockNr < totalBlocks; bit++, blockNr++)
          if (w >> bit & 1) info.freeBlocks++;
      }
    }
    if (!info.bitmapValid) info.freeBlocks = 0;
  }
  return info;
}

bool volumeName(ReadBlock rb, void *ctx, uint32_t totalBlocks, std::string &name) {
  name.clear();
  uint8_t b[BLOCK];
  if (totalBlocks < 4 || !rb(ctx, totalBlocks / 2, b)) return false;
  if ((int32_t)be32(b, 0) != T_HEADER || (int32_t)be32(b, L_SECTYPE) != ST_ROOT || !sumIsZero(b)) return false;
  name = bcplName(b);
  return true;
}

std::string latin1ToUtf8(const std::string &s) {
  std::string o;
  for (unsigned char c : s) {
    if (c < 0x80) {
      o += (char)c;
    } else {
      o += (char)(0xC0 | c >> 6);
      o += (char)(0x80 | (c & 0x3F));
    }
  }
  return o;
}

}  // namespace adfdir
