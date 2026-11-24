// AmigaMfm.h - AmigaDOS trackdisk MFM encode/decode and a flux->bitcell PLL.
// Plain C++17, no Arduino/ESP-IDF dependencies: builds and is unit-tested under env:native.
//
// Track layout and PLL follow Greaseweazle's amigados codec and track.py
// (Keir Fraser, public domain / Unlicense).
//
// Bit order: MFM bitstreams are packed MSB-first (bit 7 of byte 0 is the first cell).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace amfm {

constexpr int SECTOR_BYTES = 512;
constexpr int DD_SECTORS = 11;
constexpr int HD_SECTORS = 22;
constexpr int CYLINDERS = 80;
constexpr int TRACKS = CYLINDERS * 2;
constexpr uint32_t DD_TRACK_CELLS = 100000;   // 200 ms at 2 us/cell (300 RPM)
constexpr uint32_t HD_TRACK_CELLS = 200000;   // 200 ms at 1 us/cell
constexpr uint32_t DD_IMAGE_BYTES = (uint32_t)TRACKS * DD_SECTORS * SECTOR_BYTES;  // 901120
constexpr uint32_t HD_IMAGE_BYTES = (uint32_t)TRACKS * HD_SECTORS * SECTOR_BYTES;  // 1802240
constexpr int SECTOR_MFM_BYTES = 1088;        // AAAA AAAA 4489 4489 + info/label/sums/data
constexpr int POST_INDEX_GAP_MFM_BYTES = 256; // per 11 sectors (as Greaseweazle's master track)

inline int sectorsFor(bool hd) { return hd ? HD_SECTORS : DD_SECTORS; }
inline uint32_t cellsFor(bool hd) { return hd ? HD_TRACK_CELLS : DD_TRACK_CELLS; }
inline uint32_t trackBytes(bool hd) { return cellsFor(hd) / 8; }
// Byte offset of a track (cyl*2+head) in an ADF.
inline uint32_t trackOffset(int track, int nsec) { return (uint32_t)track * nsec * SECTOR_BYTES; }

// AmigaDOS checksum of raw (decoded) data: XOR of big-endian longs, folded to the MFM data bits.
uint32_t checksum(const uint8_t *data, size_t len);

// Encodes one track. trackData = nsec*512 bytes (the sectors in order, as in the ADF).
// out receives exactly `cells` bits (cells/8 bytes): post-index gap, sectors 0..nsec-1, then
// 0xAAAA fill up to the index. The stream is valid MFM cyclically (across the index too).
// Returns false if the sectors don't fit in `cells`.
bool encodeTrack(const uint8_t *trackData, int nsec, int trackNr, uint8_t *out, uint32_t cells);

// Decodes every AmigaDOS sector found in an MFM bitstream of `nbits` bits, at any bit alignment.
// Valid sectors (sync, format 0xFF, matching track number unless trackNr < 0, sector < nsec,
// both checksums) are copied to trackDataOut + sector*512. If a sector appears more than once
// the last valid copy wins (a longer-than-one-revolution write overwrites its own start).
// Returns a bitmask of the sectors written. *badSectors (optional) counts sync-found sectors that
// failed validation.
uint32_t decodeTrack(const uint8_t *bits, uint32_t nbits, int nsec, int trackNr,
                     uint8_t *trackDataOut, int *badSectors = nullptr);

// True if `bits` is legal MFM read cyclically: no two adjacent 1s and no more than 3 zeros in a row.
bool isValidMfm(const uint8_t *bits, uint32_t nbits);

inline int getBit(const uint8_t *bits, uint32_t i) { return (bits[i >> 3] >> (7 - (i & 7))) & 1; }

// Flux -> bitcells, using Greaseweazle's PLL (period_adj 5 %, phase_adj 60 %, clock +/-10 %).
// Feed it flux intervals in sample ticks; it appends cells (MSB-first) to the caller's buffer.
class Pll {
public:
  // cellTicks = nominal bitcell length in ticks (sampleFreq * 2 us for DD).
  void begin(float cellTicks, uint8_t *out, uint32_t capacityBits);
  void flux(uint32_t ticks);
  uint32_t bits() const { return nbits_; }
  bool overflowed() const { return overflow_; }

private:
  void put(int bit);
  uint8_t *out_ = nullptr;
  uint32_t cap_ = 0, nbits_ = 0;
  bool overflow_ = false;
  float clock_ = 0, centre_ = 0, min_ = 0, max_ = 0, ticks_ = 0;
};

}  // namespace amfm
