// Host unit tests for lib/AmigaMfm (MFM track engine + Greaseweazle flux codec).
// Run:  pio test -e native
#include <unity.h>

#include <stdint.h>
#include <string.h>

#include <random>
#include <vector>

#include "AmigaMfm.h"
#include "GwFlux.h"
#include "builtin_media.h"

using namespace amfm;
using Bytes = std::vector<uint8_t>;

void setUp() {}
void tearDown() {}

static const uint32_t SAMPLE_FREQ = 24000000;
static const uint32_t DD_CELL = SAMPLE_FREQ / 500000;  // 2 us = 48 ticks
static const uint32_t HD_CELL = SAMPLE_FREQ / 1000000; // 1 us = 24 ticks

// ---------------------------------------------------------------------------------------------
// Independent port of greaseweazle usb.py Unit._decode_flux (the host's definition of the format).
struct UsbDecoded {
  std::vector<uint32_t> flux;   // intervals
  std::vector<uint64_t> index;  // ticks between index pulses (first: from stream start)
  bool terminated = false;
};

static UsbDecoded usbDecode(const Bytes &dat) {
  UsbDecoded r;
  TEST_ASSERT_TRUE_MESSAGE(!dat.empty() && dat.back() == 0, "stream must end with 0");
  // usb.py asserts the terminator is last; the stream itself must contain no other 0.
  for (size_t k = 0; k + 1 < dat.size(); k++) TEST_ASSERT_NOT_EQUAL(0, dat[k]);
  r.terminated = true;
  int64_t ticks = 0, sinceIndex = 0;
  size_t i = 0, end = dat.size() - 1;
  auto r28 = [&](size_t at) {
    return (int64_t)((dat[at] & 254) >> 1) + ((int64_t)(dat[at + 1] & 254) << 6) +
           ((int64_t)(dat[at + 2] & 254) << 13) + ((int64_t)(dat[at + 3] & 254) << 20);
  };
  while (i < end) {
    uint8_t b = dat[i];
    if (b == 255) {
      uint8_t op = dat[i + 1];
      int64_t val = r28(i + 2);
      i += 6;
      if (op == 1) {
        r.index.push_back((uint64_t)(sinceIndex + ticks + val));
        sinceIndex = -(ticks + val);
      } else if (op == 2) {
        ticks += val;
      } else {
        TEST_FAIL_MESSAGE("bad opcode");
      }
    } else {
      int64_t val;
      if (b < 250) {
        val = b;
        i += 1;
      } else {
        val = 250 + (b - 250) * 255 + (dat[i + 1] - 1);
        i += 2;
      }
      ticks += val;
      r.flux.push_back((uint32_t)ticks);
      sinceIndex += ticks;
      ticks = 0;
    }
  }
  return r;
}

// ---------------------------------------------------------------------------------------------
// Helpers

static Bytes randomBytes(size_t n, uint32_t seed) {
  std::mt19937 g(seed);
  Bytes b(n);
  for (auto &x : b) x = (uint8_t)g();
  return b;
}

static Bytes testAImage() {
  Bytes img(DD_IMAGE_BYTES);
  builtinRead(&BUILTIN_IMAGES[0], 0, img.data(), DD_IMAGE_BYTES);
  return img;
}

static Bytes encode(const uint8_t *trackData, int nsec, int track, uint32_t cells) {
  Bytes mfm(cells / 8);
  TEST_ASSERT_TRUE(encodeTrack(trackData, nsec, track, mfm.data(), cells));
  return mfm;
}

// Runs a Streamer to completion with varying chunk sizes.
static Bytes stream(const Bytes &mfm, uint32_t cells, uint32_t cellTicks, uint32_t startBit,
                    const gwflux::Streamer::Params &p, uint32_t jitter = 0,
                    gwflux::Streamer *out = nullptr) {
  gwflux::Streamer s;
  s.begin(mfm.data(), cells, cellTicks, startBit, p, jitter);
  Bytes res;
  uint8_t buf[512];
  size_t chunk = 8;
  for (int guard = 0; !s.done() && guard < 10000000; guard++) {
    size_t n = s.fill(buf, chunk);
    res.insert(res.end(), buf, buf + n);
    chunk = chunk >= 512 ? 8 : chunk * 3 + 1;
    if (chunk > 512) chunk = 512;
  }
  TEST_ASSERT_TRUE(s.done());
  if (out) *out = s;
  return res;
}

static Bytes pllBits(const std::vector<uint32_t> &flux, uint32_t cellTicks, uint32_t *nbits) {
  Bytes bits(64 * 1024);
  Pll pll;
  pll.begin((float)cellTicks, bits.data(), (uint32_t)bits.size() * 8);
  for (uint32_t f : flux) pll.flux(f);
  TEST_ASSERT_FALSE(pll.overflowed());
  *nbits = pll.bits();
  return bits;
}

// Full read path: track -> flux stream -> (host decode) -> PLL -> sectors.
static void checkRoundTrip(const uint8_t *trackData, int nsec, int track, uint32_t cells,
                           uint32_t cellTicks, uint32_t startBit,
                           const gwflux::Streamer::Params &p, uint32_t jitter) {
  Bytes mfm = encode(trackData, nsec, track, cells);
  Bytes st = stream(mfm, cells, cellTicks, startBit, p, jitter);
  UsbDecoded d = usbDecode(st);
  uint32_t nbits;
  Bytes bits = pllBits(d.flux, cellTicks, &nbits);
  Bytes out((size_t)nsec * SECTOR_BYTES, 0xEE);
  uint32_t mask = decodeTrack(bits.data(), nbits, nsec, track, out.data());
  char msg[64];
  snprintf(msg, sizeof msg, "track %d start %u", track, (unsigned)startBit);
  TEST_ASSERT_EQUAL_HEX32_MESSAGE((1u << nsec) - 1, mask, msg);
  TEST_ASSERT_EQUAL_MEMORY_MESSAGE(trackData, out.data(), (size_t)nsec * SECTOR_BYTES, msg);
}

// Transition times (ticks) of a cyclic MFM track over `revs` revolutions, cell centres.
static std::vector<double> transitions(const Bytes &mfm, uint32_t cells, double cellTicks, int revs) {
  std::vector<double> t;
  for (int r = 0; r < revs; r++)
    for (uint32_t i = 0; i < cells; i++)
      if (getBit(mfm.data(), i)) t.push_back(((double)r * cells + i + 0.5) * cellTicks);
  return t;
}

static std::vector<uint32_t> intervals(const std::vector<double> &t) {
  std::vector<uint32_t> f;
  double prev = 0;
  for (double x : t) {
    long d = lround(x - prev);
    if (d > 0) {
      f.push_back((uint32_t)d);
      prev += (double)d;  // keep rounding error from accumulating
    }
  }
  return f;
}

// ---------------------------------------------------------------------------------------------
// Flux byte codec

void test_n28_roundtrip() {
  const uint32_t vals[] = {0, 1, 2, 127, 128, 255, 0x3FFF, 0x4000, 0x1FFFFF, 0x200000,
                           0x0ABCDEF, gwflux::N28_MAX};
  for (uint32_t v : vals) {
    uint8_t b[4];
    gwflux::putN28(b, v);
    for (int k = 0; k < 4; k++) TEST_ASSERT_EQUAL_HEX8(1, b[k] & 1);  // bit 0 always set
    TEST_ASSERT_EQUAL_UINT32(v, gwflux::getN28(b));
  }
}

void test_interval_encoding_matches_usb_py() {
  // Every value up to well past the 2-byte limit, then large ones.
  std::vector<uint32_t> vals;
  for (uint32_t t = 1; t <= 4000; t++) vals.push_back(t);
  const uint32_t big[] = {100000, 2400, 1000000, gwflux::N28_MAX - 1};
  for (uint32_t t : big) vals.push_back(t);
  for (uint32_t t : vals) {
    uint8_t b[8];
    size_t n = gwflux::putInterval(b, t);
    size_t want = t < 250 ? 1 : t <= 1524 ? 2 : 7;
    TEST_ASSERT_EQUAL_UINT32(want, n);
    Bytes s(b, b + n);
    s.push_back(0);
    UsbDecoded d = usbDecode(s);
    TEST_ASSERT_EQUAL_UINT32(1, d.flux.size());
    TEST_ASSERT_EQUAL_UINT32(t, d.flux[0]);
  }
  uint8_t b[8];
  TEST_ASSERT_EQUAL_UINT32(0, gwflux::putInterval(b, 0));
  // Spot-check exact bytes.
  TEST_ASSERT_EQUAL_UINT32(2, gwflux::putInterval(b, 250));
  TEST_ASSERT_EQUAL_HEX8(250, b[0]);
  TEST_ASSERT_EQUAL_HEX8(1, b[1]);
  TEST_ASSERT_EQUAL_UINT32(2, gwflux::putInterval(b, 1524));
  TEST_ASSERT_EQUAL_HEX8(254, b[0]);
  TEST_ASSERT_EQUAL_HEX8(255, b[1]);
}

void test_index_and_space_ops() {
  Bytes s;
  uint8_t b[8];
  auto add = [&](size_t n) { s.insert(s.end(), b, b + n); };
  add(gwflux::putInterval(b, 100));
  add(gwflux::putIndex(b, 30));
  add(gwflux::putInterval(b, 100));
  add(gwflux::putSpace(b, 1000));
  add(gwflux::putInterval(b, 50));
  s.push_back(0);

  UsbDecoded d = usbDecode(s);
  TEST_ASSERT_EQUAL_UINT32(3, d.flux.size());
  TEST_ASSERT_EQUAL_UINT32(100, d.flux[0]);
  TEST_ASSERT_EQUAL_UINT32(100, d.flux[1]);
  TEST_ASSERT_EQUAL_UINT32(1050, d.flux[2]);
  TEST_ASSERT_EQUAL_UINT32(1, d.index.size());
  TEST_ASSERT_EQUAL_UINT64(130, d.index[0]);

  // Our own parser agrees.
  std::vector<uint32_t> flux, idx;
  size_t used = gwflux::parse(
      s.data(), s.size(), [&](uint32_t t) { flux.push_back(t); },
      [&](uint32_t t) { idx.push_back(t); });
  TEST_ASSERT_EQUAL_UINT32(s.size(), used);
  TEST_ASSERT_EQUAL_UINT32(3, flux.size());
  TEST_ASSERT_EQUAL_UINT32(1050, flux[2]);
  TEST_ASSERT_EQUAL_UINT32(1, idx.size());
  TEST_ASSERT_EQUAL_UINT32(30, idx[0]);

  // Truncated stream / unknown opcode are rejected.
  auto none = [](uint32_t) {};
  TEST_ASSERT_EQUAL_UINT32(0, gwflux::parse(s.data(), s.size() - 1, none, none));
  const uint8_t badop[] = {255, 9, 1, 1, 1, 1, 0};
  TEST_ASSERT_EQUAL_UINT32(0, gwflux::parse(badop, sizeof badop, none, none));
}

// ---------------------------------------------------------------------------------------------
// Track encoding

void test_encode_track_layout() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 1);
  Bytes mfm = encode(data.data(), DD_SECTORS, 7, DD_TRACK_CELLS);
  TEST_ASSERT_TRUE(isValidMfm(mfm.data(), DD_TRACK_CELLS));
  // Gap is 0xAAAA from the index.
  TEST_ASSERT_EQUAL_HEX8(0xAA, mfm[0]);
  TEST_ASSERT_EQUAL_HEX8(0xAA, mfm[mfm.size() - 1]);
  // Sector s starts after the post-index gap: AAAA AAAA 4489 4489. The very first clock bit
  // is 0 when the previous sector's last data bit is 1 (0x2A), as MFM requires.
  for (int s = 0; s < DD_SECTORS; s++) {
    const uint8_t *p = mfm.data() + POST_INDEX_GAP_MFM_BYTES + s * SECTOR_MFM_BYTES;
    const uint8_t want[7] = {0xAA, 0xAA, 0xAA, 0x44, 0x89, 0x44, 0x89};
    TEST_ASSERT_EQUAL_HEX8(0x2A, p[0] & 0x7F);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p + 1, 7);
  }
  // Too short a track is refused.
  Bytes small(1000);
  TEST_ASSERT_FALSE(encodeTrack(data.data(), DD_SECTORS, 0, small.data(), 8000));
}

void test_checksum_matches_mfm_definition() {
  // AmigaDOS defines the checksum over the MFM odd/even longs; ours works on raw data.
  Bytes d = randomBytes(512, 2);
  uint32_t mfmSum = 0;
  for (int i = 0; i < 512; i += 4) {
    uint32_t l = ((uint32_t)d[i] << 24) | (d[i + 1] << 16) | (d[i + 2] << 8) | d[i + 3];
    mfmSum ^= (l >> 1) & 0x55555555u;
    mfmSum ^= l & 0x55555555u;
  }
  TEST_ASSERT_EQUAL_HEX32(mfmSum & 0x55555555u, checksum(d.data(), d.size()));
}

// ---------------------------------------------------------------------------------------------
// Round trips

void test_roundtrip_all_tracks_test_a() {
  Bytes img = testAImage();
  std::mt19937 g(42);
  gwflux::Streamer::Params p;
  p.ticks = SAMPLE_FREQ / 1000 * 259;  // FloppyBridge's learnt-speed read window
  for (int t = 0; t < TRACKS; t++)
    checkRoundTrip(img.data() + trackOffset(t, DD_SECTORS), DD_SECTORS, t, DD_TRACK_CELLS,
                   DD_CELL, g() % DD_TRACK_CELLS, p, 0);
}

void test_roundtrip_random_image_index_mode_with_jitter() {
  Bytes img = randomBytes(DD_IMAGE_BYTES, 3);
  std::mt19937 g(7);
  gwflux::Streamer::Params p;  // FloppyBridge index-aligned read
  p.maxIndex = 1;
  p.linger = SAMPLE_FREQ / 1000 * 259;
  for (int t = 0; t < TRACKS; t++)
    checkRoundTrip(img.data() + trackOffset(t, DD_SECTORS), DD_SECTORS, t, DD_TRACK_CELLS,
                   DD_CELL, g() % DD_TRACK_CELLS, p, 1234 + t);
}

void test_roundtrip_hd() {
  Bytes img = randomBytes(HD_SECTORS * SECTOR_BYTES * 4, 4);
  gwflux::Streamer::Params p;
  p.ticks = SAMPLE_FREQ / 1000 * 259;
  for (int k = 0; k < 4; k++)
    checkRoundTrip(img.data() + k * HD_SECTORS * SECTOR_BYTES, HD_SECTORS, 100 + k,
                   HD_TRACK_CELLS, HD_CELL, 777u * (k + 1), p, 0);
}

// ---------------------------------------------------------------------------------------------
// Streamer termination and index semantics (firmware rules)

void test_streamer_ticks_limit() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 5);
  Bytes mfm = encode(data.data(), DD_SECTORS, 0, DD_TRACK_CELLS);
  gwflux::Streamer::Params p;
  p.ticks = 6000000;  // 1.25 rev
  UsbDecoded d = usbDecode(stream(mfm, DD_TRACK_CELLS, DD_CELL, 50000, p));
  uint64_t total = 0;
  for (uint32_t f : d.flux) total += f;
  TEST_ASSERT_TRUE(total <= p.ticks);
  TEST_ASSERT_TRUE(total > p.ticks - 4 * DD_CELL);
  // Start half-way round: one index after 50000 cells, the next would be at 7.2M (> limit).
  TEST_ASSERT_EQUAL_UINT32(1, d.index.size());
  TEST_ASSERT_EQUAL_UINT64(50000ull * DD_CELL, d.index[0]);
}

void test_streamer_index_limit_and_linger() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 6);
  Bytes mfm = encode(data.data(), DD_SECTORS, 0, DD_TRACK_CELLS);
  gwflux::Streamer::Params p;
  p.maxIndex = 3;  // what `gw read` sends for revs=2
  p.linger = SAMPLE_FREQ / 2000;  // firmware default 500 us
  gwflux::Streamer s;
  UsbDecoded d = usbDecode(stream(mfm, DD_TRACK_CELLS, DD_CELL, 12345, p, 0, &s));
  TEST_ASSERT_EQUAL_UINT32(3, d.index.size());
  TEST_ASSERT_EQUAL_UINT64((DD_TRACK_CELLS - 12345ull) * DD_CELL, d.index[0]);
  TEST_ASSERT_EQUAL_UINT64(4800000, d.index[1]);  // exactly one 200 ms revolution
  TEST_ASSERT_EQUAL_UINT64(4800000, d.index[2]);
  // Flux continues for the linger time after the 3rd index, and no further.
  uint64_t total = 0;
  for (uint32_t f : d.flux) total += f;
  uint64_t third = d.index[0] + d.index[1] + d.index[2];
  TEST_ASSERT_TRUE(total <= third + p.linger);
  TEST_ASSERT_TRUE(total > third + p.linger - 4 * DD_CELL);

  // ticks limit shorter than the index limit wins.
  p.ticks = 1000000;
  d = usbDecode(stream(mfm, DD_TRACK_CELLS, DD_CELL, 0, p));
  uint64_t t2 = 0;
  for (uint32_t f : d.flux) t2 += f;
  TEST_ASSERT_TRUE(t2 <= 1000000);
  TEST_ASSERT_EQUAL_UINT32(1, d.index.size());  // starting at the index: pulse at t=0
  TEST_ASSERT_EQUAL_UINT64(0, d.index[0]);
}

void test_streamer_blank_track_has_index_only() {
  Bytes blank(DD_TRACK_CELLS / 8, 0);
  gwflux::Streamer::Params p;
  p.ticks = 9800000;
  UsbDecoded d = usbDecode(stream(blank, DD_TRACK_CELLS, DD_CELL, 0, p));
  TEST_ASSERT_EQUAL_UINT32(0, d.flux.size());
  TEST_ASSERT_EQUAL_UINT32(3, d.index.size());  // t = 0, 200 ms, 400 ms
}

void test_streamer_dd_stream_is_one_byte_per_flux() {
  Bytes img = testAImage();
  Bytes mfm = encode(img.data(), DD_SECTORS, 0, DD_TRACK_CELLS);
  gwflux::Streamer::Params p;
  p.ticks = 4800000;
  Bytes st = stream(mfm, DD_TRACK_CELLS, DD_CELL, 0, p);
  UsbDecoded d = usbDecode(st);
  // Index ops (6 bytes each; here at t=0 and at the 200 ms deadline) + terminator; everything
  // else is 1 byte per flux.
  TEST_ASSERT_EQUAL_UINT32(2, d.index.size());
  TEST_ASSERT_EQUAL_UINT32(d.flux.size() + 6 * d.index.size() + 1, st.size());
  TEST_ASSERT_TRUE(st.size() < 52000);
}

// ---------------------------------------------------------------------------------------------
// Decoder robustness

void test_decode_leading_garbage_odd_alignment() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 8);
  Bytes mfm = encode(data.data(), DD_SECTORS, 33, DD_TRACK_CELLS);
  const uint32_t shift = 37;  // odd bit offset
  uint32_t nbits = shift + DD_TRACK_CELLS + 64;
  Bytes bits((nbits + 7) / 8, 0);
  std::mt19937 g(9);
  auto set = [&](uint32_t i, int v) {
    if (v) bits[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
  };
  for (uint32_t i = 0; i < shift; i++) set(i, g() & 1);
  for (uint32_t i = 0; i < DD_TRACK_CELLS; i++) set(shift + i, getBit(mfm.data(), i));
  Bytes out(data.size());
  TEST_ASSERT_EQUAL_HEX32(0x7FF, decodeTrack(bits.data(), nbits, DD_SECTORS, 33, out.data()));
  TEST_ASSERT_EQUAL_MEMORY(data.data(), out.data(), data.size());
}

void test_pll_with_20pct_jitter_and_speed_error() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 10);
  Bytes mfm = encode(data.data(), DD_SECTORS, 12, DD_TRACK_CELLS);
  const double speeds[] = {0.97, 1.0, 1.03};  // spindle +/-3 %
  for (double sp : speeds) {
    std::mt19937 g(11);
    std::uniform_real_distribution<double> u(-0.2, 0.2);
    auto t = transitions(mfm, DD_TRACK_CELLS, DD_CELL * sp, 2);
    for (auto &x : t) x += u(g) * DD_CELL;  // each transition moved up to 20 % of a cell
    uint32_t nbits;
    Bytes bits = pllBits(intervals(t), DD_CELL, &nbits);
    Bytes out(data.size());
    TEST_ASSERT_EQUAL_HEX32(0x7FF, decodeTrack(bits.data(), nbits, DD_SECTORS, 12, out.data()));
    TEST_ASSERT_EQUAL_MEMORY(data.data(), out.data(), data.size());
  }
}

void test_corrupted_sector_drops_only_that_sector() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 12);
  Bytes mfm = encode(data.data(), DD_SECTORS, 3, DD_TRACK_CELLS);
  // Flip a data bit inside sector 5's data area.
  size_t at = POST_INDEX_GAP_MFM_BYTES + 5 * SECTOR_MFM_BYTES + 8 + 56 + 300;
  mfm[at] ^= 0x01;
  Bytes out(data.size(), 0);
  int bad = 0;
  uint32_t mask = decodeTrack(mfm.data(), DD_TRACK_CELLS, DD_SECTORS, 3, out.data(), &bad);
  TEST_ASSERT_EQUAL_HEX32(0x7FF & ~(1u << 5), mask);
  TEST_ASSERT_EQUAL_INT(1, bad);
  for (int s = 0; s < DD_SECTORS; s++)
    if (s != 5)
      TEST_ASSERT_EQUAL_MEMORY(data.data() + s * 512, out.data() + s * 512, 512);
}

void test_wrong_track_number_rejected() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 13);
  Bytes mfm = encode(data.data(), DD_SECTORS, 20, DD_TRACK_CELLS);
  Bytes out(data.size());
  TEST_ASSERT_EQUAL_HEX32(0, decodeTrack(mfm.data(), DD_TRACK_CELLS, DD_SECTORS, 21, out.data()));
  TEST_ASSERT_EQUAL_HEX32(0x7FF, decodeTrack(mfm.data(), DD_TRACK_CELLS, DD_SECTORS, -1, out.data()));
}

void test_last_copy_of_a_sector_wins() {
  Bytes oldData = randomBytes(DD_SECTORS * SECTOR_BYTES, 14);
  Bytes newData = randomBytes(DD_SECTORS * SECTOR_BYTES, 15);
  Bytes a = encode(oldData.data(), DD_SECTORS, 9, DD_TRACK_CELLS);
  Bytes b = encode(newData.data(), DD_SECTORS, 9, DD_TRACK_CELLS);
  Bytes both = a;
  both.insert(both.end(), b.begin(), b.end());
  Bytes out(newData.size());
  TEST_ASSERT_EQUAL_HEX32(0x7FF, decodeTrack(both.data(), 2 * DD_TRACK_CELLS, DD_SECTORS, 9, out.data()));
  TEST_ASSERT_EQUAL_MEMORY(newData.data(), out.data(), newData.size());
}

// Write path as the hosts send it: flux stream -> parse -> PLL -> sectors.
void test_write_streams_from_gw_and_floppybridge() {
  Bytes data = randomBytes(DD_SECTORS * SECTOR_BYTES, 16);
  Bytes mfm = encode(data.data(), DD_SECTORS, 50, DD_TRACK_CELLS);
  std::mt19937 g(17);

  for (int host = 0; host < 2; host++) {
    auto t = transitions(mfm, DD_TRACK_CELLS, DD_CELL, 1);
    if (host == 1) {
      // FloppyBridge: Amiga precompensation (+/-140 ns = 3.36 ticks) on cylinder >= 40.
      std::uniform_int_distribution<int> pc(-1, 1);
      for (auto &x : t) x += pc(g) * 3.36;
    }
    auto f = intervals(t);
    if (host == 0) f.push_back(SAMPLE_FREQ / 10000);  // usb.py's 100 us dummy final flux
    Bytes s;
    uint8_t b[8];
    for (uint32_t v : f) {
      size_t n = gwflux::putInterval(b, v);
      s.insert(s.end(), b, b + n);
    }
    s.push_back(0);

    Bytes bits(32 * 1024);
    Pll pll;
    pll.begin((float)DD_CELL, bits.data(), (uint32_t)bits.size() * 8);
    size_t used = gwflux::parse(
        s.data(), s.size(), [&](uint32_t v) { pll.flux(v); }, [](uint32_t) {});
    TEST_ASSERT_EQUAL_UINT32(s.size(), used);
    Bytes out(data.size());
    TEST_ASSERT_EQUAL_HEX32(0x7FF, decodeTrack(bits.data(), pll.bits(), DD_SECTORS, 50, out.data()));
    TEST_ASSERT_EQUAL_MEMORY(data.data(), out.data(), data.size());
  }
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_n28_roundtrip);
  RUN_TEST(test_interval_encoding_matches_usb_py);
  RUN_TEST(test_index_and_space_ops);
  RUN_TEST(test_encode_track_layout);
  RUN_TEST(test_checksum_matches_mfm_definition);
  RUN_TEST(test_roundtrip_all_tracks_test_a);
  RUN_TEST(test_roundtrip_random_image_index_mode_with_jitter);
  RUN_TEST(test_roundtrip_hd);
  RUN_TEST(test_streamer_ticks_limit);
  RUN_TEST(test_streamer_index_limit_and_linger);
  RUN_TEST(test_streamer_blank_track_has_index_only);
  RUN_TEST(test_streamer_dd_stream_is_one_byte_per_flux);
  RUN_TEST(test_decode_leading_garbage_odd_alignment);
  RUN_TEST(test_pll_with_20pct_jitter_and_speed_error);
  RUN_TEST(test_corrupted_sector_drops_only_that_sector);
  RUN_TEST(test_wrong_track_number_rejected);
  RUN_TEST(test_last_copy_of_a_sector_wins);
  RUN_TEST(test_write_streams_from_gw_and_floppybridge);
  return UNITY_END();
}
