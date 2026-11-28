// AmigaDb.h - reader for the software catalogue (amigadb.bin, docs/DESIGN.md "Catalogue"):
// 38,846 Amiga titles with the CRC32s of their known disk images, built on the PC by
// tools/build_amigadb.py and read in place from a (pointer, length) view: a file in memory in
// the host tests, the mapped flash partition on the drive.
//
// Plain C++17, no ESP-IDF, no heap, no mutable state after open(): one Db may be read from any
// number of tasks at once. Every multi-byte field is read with memcpy, and every offset and
// index is checked against the view, so a damaged file gives an error or no result, never a
// read outside it. The device does no Unicode work: queries are folded with the ASCII fold().
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace amigadb {

constexpr uint16_t VERSION = 1;
constexpr size_t HEADER_SIZE = 64;
constexpr size_t MAX_SEARCH = 64;  // search() returns at most this many
constexpr size_t MAX_QUERY = 128;  // query bytes looked at
constexpr const char *IMAGE_BASE_URL = "https://images.launchbox-app.com/";  // the only copy
constexpr const char *WIKI_PREFIX = "https://en.wikipedia.org/wiki/";

enum class Status { Ok, TooSmall, BadMagic, BadVersion, BadSize, BadSections, BadCrc };
const char *statusName(Status s);  // "ok", "too small", "bad magic", ...

struct Entry {
  uint16_t rec = 0;
  const char *name = nullptr, *id = nullptr;
  const char *publisher = nullptr;  // nullptr if none
  uint16_t year = 0;                // 0 = unknown
  uint8_t type = 0, discCount = 0;
};
struct Hit {
  uint16_t rec;
  uint8_t disk, of;  // of 0 = unknown (a single-disk release)
};
struct Disk {
  uint32_t crc;
  uint8_t disk, of;
};
struct Image {
  uint8_t kind;    // 0 Logo, 1 Disc, 2 Fanart, 3 Screenshot
  uint8_t region;  // 0 none, 1 EU, ... (regionCode)
  char file[48];   // "r2_<uuid>.png": append to IMAGE_BASE_URL
};

class Db {
public:
  // Checks the header and section table only (fast). Until it returns Ok every read returns
  // nothing. Pointers handed out point into the view and are valid while it is.
  Status open(const uint8_t *base, size_t len);
  bool isOpen() const { return base_ != nullptr; }
  // The whole-file CRC32 (slow: reads every byte). The drive checks in pieces instead, with
  // storedCrc() and fileSize().
  Status verifyCrc() const;
  uint32_t storedCrc() const { return crc_; }
  uint32_t fileSize() const { return size_; }

  uint32_t count() const { return nrec_; }
  uint32_t diskCount() const { return ndisk_; }
  uint32_t imageCount() const { return nimg_; }
  uint32_t publisherCount() const { return npub_; }
  uint32_t buildDate() const { return date_; }

  bool get(uint16_t rec, Entry &out) const;
  // Best first (names starting with the query, then a word starting with it, then the query
  // anywhere; by search key within each), no duplicates, at most min(max, MAX_SEARCH). The query
  // is folded with fold() first. A one-character query matches name starts only; an empty one
  // matches nothing.
  size_t search(const char *query, uint16_t *recs, size_t max) const;
  // Every record holding a disk with this CRC32 (a pack holds several titles), in CRC-index order.
  size_t lookupCrc(uint32_t crc, Hit *hits, size_t max) const;
  // A record's disks, by disk number then CRC.
  size_t disks(uint16_t rec, Disk *out, size_t max) const;
  // IDs are compared as bytes: an all-digit ID is just a string.
  bool findId(const char *id, uint16_t &rec) const;
  size_t images(uint16_t rec, Image *out, size_t max) const;
  // The record's link (the Wikipedia prefix put back), or nullptr if it has none or buf is too small.
  const char *url(uint16_t rec, char *buf, size_t len) const;
  // The search key of a record (for tests and diagnostics).
  const char *key(uint16_t rec) const;
  // Reads the search keys from a copy of the KEYS section (keysSection() bytes, e.g. in PSRAM)
  // instead of the view; nullptr goes back to the view. Call right after open().
  void useKeys(const char *copy) { keysCopy_ = copy; }
  const uint8_t *keysSection(size_t *len) const;  // the KEYS section in the view

private:
  struct Sec {
    uint32_t off = 0, len = 0;
  };
  uint16_t u16(size_t off) const;
  uint32_t u32(size_t off) const;
  const char *str(const Sec &s, uint32_t off) const;  // nullptr unless off lies inside s
  bool rec20(uint16_t rec, uint32_t &nameOff, uint32_t &keyOff, uint16_t &pub, uint16_t &year, uint8_t &type,
             uint8_t &discs, uint32_t &discStart) const;
  const char *keyAt(uint16_t rec) const;

  const uint8_t *base_ = nullptr;
  const char *keysCopy_ = nullptr;
  size_t len_ = 0;
  uint32_t size_ = 0, crc_ = 0, nrec_ = 0, ndisk_ = 0, nimg_ = 0, npub_ = 0, date_ = 0;
  uint32_t nimgIdx_ = 0, nurl_ = 0;
  Sec records_, names_, keys_, pubs_, disks_, crcIdx_, nameIdx_, ids_, idIdx_, imgIdx_, imgs_, urls_;
};

// ASCII-only fold: A-Z lower-cased, a-z and 0-9 kept, every run of anything else (bytes >= 0x80
// too) -> one space, trimmed. Idempotent on folded text. Returns the length written (out always
// NUL-terminated when outLen > 0).
size_t fold(const char *in, char *out, size_t outLen);

const char *typeName(uint8_t type);         // "Application", "Game", ... ; "Unknown"
const char *regionCode(uint8_t region);     // "" (none), "EU", ...
const char *regionName(uint8_t region);     // "No region recorded", "Europe", ...
const char *imageKindName(uint8_t kind);    // "Logo", "Disc", "Fanart", "Screenshot"

}  // namespace amigadb
