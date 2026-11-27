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

}  // namespace adffmt
