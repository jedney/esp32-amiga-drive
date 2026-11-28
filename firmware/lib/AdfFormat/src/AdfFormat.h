// AdfFormat.h - disk image checks: CRC32 (IEEE 802.3, as zip and TOSEC use) and SHA-1, both
// incremental, so a file can be hashed as it is read in pieces. Plain C++17, no ESP-IDF
// dependencies (the firmware uses these too, so the drive and the tests agree).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>

namespace adffmt {

// CRC32 of `n` bytes, continuing from `crc` (0 to start): crc32(b, crc32(a)) == crc32(a + b).
uint32_t crc32(const void *data, size_t n, uint32_t crc = 0);

// SHA-1 (FIPS 180-4). update() any number of times, then finish() once.
class Sha1 {
public:
  Sha1();
  void update(const void *data, size_t n);
  void finish(uint8_t digest[20]);
  std::string hex();  // finish() as 40 lower-case hex digits

private:
  void block(const uint8_t *p);
  uint32_t h_[5];
  uint64_t bytes_ = 0;
  uint8_t buf_[64];
  size_t used_ = 0;
};

// Lower-case hex of n bytes.
std::string hex(const uint8_t *p, size_t n);
// CRC32 as 8 lower-case hex digits.
std::string crcHex(uint32_t crc);

// ------------------------------------------------------------------ blank formatted disks
constexpr uint32_t DD_BYTES = 901120, HD_BYTES = 1802240;  // 1760 / 3520 blocks of 512 bytes

// An AmigaDOS date: days since 1 January 1978, minutes past midnight, ticks (1/50 s).
struct AmigaDate {
  uint32_t days = 0, mins = 0, ticks = 0;
};
AmigaDate amigaDate(int64_t unixSeconds);  // before 1978: all zero

// A volume name for a new disk, from UTF-8: 1-30 Latin-1 characters, none of ':' '/' or control
// characters. Returns "" and the Latin-1 bytes in *latin1, or a plain-language reason.
std::string checkVolumeName(const std::string &utf8, std::string *latin1);

// Writes an empty, formatted AmigaDOS disk into buf (DD_BYTES or HD_BYTES bytes): the boot block
// "DOS" + dosType (0 OFS, 1 FFS, 2 OFS-INTL, 3 FFS-INTL) with a zeroed body and no boot checksum
// (not bootable, as Workbench's Format leaves it), the root block in the middle of the disk (hash
// table, name, dates, bitmap pointer, checksum) and one bitmap block after it with every block
// free except the root and the bitmap. volume: UTF-8 (checkVolumeName). Returns "" or why not.
std::string formatAdf(uint8_t *buf, bool hd, uint8_t dosType, const std::string &volume, int64_t unixNow);

// "OFS", "FFS", "OFS-INTL", "FFS-INTL" (any case) -> 0..3; false for anything else.
bool parseDosType(const std::string &name, uint8_t *type);

}  // namespace adffmt
