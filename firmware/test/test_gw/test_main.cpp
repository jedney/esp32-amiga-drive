// Host unit tests for lib/GwProtocol: the Greaseweazle-compatible controller, driven with the
// byte sequences that FloppyBridge and the `gw` tools send (docs/greaseweazle-protocol.md §2).
// Run:  pio test -e native
#include <unity.h>

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <deque>
#include <initializer_list>
#include <random>
#include <vector>

#include "AmigaMfm.h"
#include "GwFlux.h"
#include "GwProtocol.h"
#include "builtin_media.h"

using Bytes = std::vector<uint8_t>;
using namespace gw;

void setUp() {}
void tearDown() {}

// ------------------------------------------------------------------------------------- mocks

struct MockTransport : Transport {
  std::deque<uint8_t> in;
  Bytes host;  // everything the device sent, as the host received it
  size_t writeLimit = SIZE_MAX;
  int clears = 0;
  size_t read(uint8_t *b, size_t max) override {
    size_t n = std::min(max, in.size());
    for (size_t i = 0; i < n; i++) { b[i] = in.front(); in.pop_front(); }
    return n;
  }
  size_t write(const uint8_t *b, size_t n) override {
    n = std::min(n, writeLimit);
    host.insert(host.end(), b, b + n);
    return n;
  }
  std::vector<size_t> flushAt;  // host.size() at each flush
  void flush() override { flushAt.push_back(host.size()); }
  void clear() override { in.clear(); clears++; }
  int discards = 0;
  void discardOutput() override { discards++; }
};

struct MockDrive : Drive {
  Bytes img;
  bool in = true, wp = false, latched = true;
  uint32_t changes = 0, steps = 0, sectorWrites = 0;
  bool present() override { return in; }
  bool writeProtected() override { return !in || wp; }
  bool hd() override { return false; }
  bool diskChangeLatched() override { return latched; }
  void stepPulse() override { steps++; if (in) latched = false; }
  uint32_t changeCount() override { return changes; }
  bool readTrack(int t, uint8_t *buf) override {
    memcpy(buf, img.data() + amfm::trackOffset(t, 11), 11 * 512);
    return true;
  }
  bool writeTrack(int t, const uint8_t *data, uint32_t mask, uint32_t *changed) override {
    *changed = 0;
    for (int s = 0; s < 11; s++) {
      if (!(mask & (1u << s))) continue;
      uint8_t *p = img.data() + amfm::trackOffset(t, 11) + s * 512;
      if (memcmp(p, data + s * 512, 512)) {
        memcpy(p, data + s * 512, 512);
        *changed |= 1u << s;
        sectorWrites++;
      }
    }
    return true;
  }
  void eject() { in = false; latched = true; changes++; }
  void insert() { in = true; changes++; }
};

struct VClock : Platform {
  uint64_t now = 123456;
  uint32_t micros() override { return (uint32_t)now; }
  void delayUs(uint32_t us) override { now += us; }
};

struct Recorder : EventSink {
  std::vector<Event> ev;
  void event(const Event &e) override { ev.push_back(e); }
  int count(Ev t) const { int n = 0; for (auto &e : ev) n += e.type == t; return n; }
};

struct Rig {
  MockTransport t;
  MockDrive d;
  VClock p;
  Recorder rec;
  Bytes tb = Bytes(25000), sec = Bytes(22 * 512), fin = Bytes(128 * 1024), pll = Bytes(80 * 1024);
  Device dev;

  explicit Rig(const Bytes &image)
      : dev(t, d, p, Buffers{tb.data(), tb.size(), sec.data(), sec.size(), fin.data(), fin.size(),
                             pll.data(), pll.size()},
            &rec) {
    d.img = image;
  }

  void run() {
    for (int i = 0; i < 2000000 && (dev.busy() || !t.in.empty()); i++) dev.process();
  }
  void send(const Bytes &b) {
    t.in.insert(t.in.end(), b.begin(), b.end());
    run();
  }
  Bytes take(size_t n) {
    TEST_ASSERT_TRUE_MESSAGE(t.host.size() >= n, "device sent too little");
    Bytes r(t.host.begin(), t.host.begin() + n);
    t.host.erase(t.host.begin(), t.host.begin() + n);
    return r;
  }
  Bytes takeStream() {  // up to and including the 0 terminator
    auto z = std::find(t.host.begin(), t.host.end(), 0);
    TEST_ASSERT_TRUE_MESSAGE(z != t.host.end(), "stream not terminated");
    Bytes r(t.host.begin(), z + 1);
    t.host.erase(t.host.begin(), z + 1);
    return r;
  }
  // Sends a command and checks the [cmd, ack] reply.
  void ok(const Bytes &c, uint8_t ack = ACK_OKAY) {
    send(c);
    Bytes r = take(2);
    char m[48];
    snprintf(m, sizeof m, "cmd %u", c[0]);
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(c[0], r[0], m);
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(ack, r[1], m);
  }
  uint8_t pin(uint8_t n) {
    ok({CMD_GET_PIN, 3, n});
    return take(1)[0];
  }
};

static Bytes testA() {
  Bytes img(amfm::DD_IMAGE_BYTES);
  builtinRead(&BUILTIN_IMAGES[0], 0, img.data(), (uint32_t)img.size());
  return img;
}

static Bytes randomImage(uint32_t seed) {
  std::mt19937 g(seed);
  Bytes b(amfm::DD_IMAGE_BYTES);
  for (auto &x : b) x = (uint8_t)g();
  return b;
}

static Bytes u32(uint32_t v) { return {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; }
static Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes r;
  for (auto &p : parts) r.insert(r.end(), p.begin(), p.end());
  return r;
}

// Host-side decode of a ReadFlux stream into sectors.
struct Decoded { uint32_t mask; Bytes data; std::vector<uint32_t> index; };
static Decoded decodeStream(const Bytes &s, int track) {
  Bytes bits(64 * 1024);
  amfm::Pll pll;
  pll.begin(48.0f, bits.data(), (uint32_t)bits.size() * 8);
  Decoded d;
  uint64_t sinceIdx = 0;
  size_t used = gwflux::parse(
      s.data(), s.size(), [&](uint32_t t) { pll.flux(t); sinceIdx += t; },
      [&](uint32_t t) { d.index.push_back((uint32_t)(sinceIdx + t)); sinceIdx = -(uint64_t)t; });
  TEST_ASSERT_EQUAL_UINT32(s.size(), used);
  d.data.assign(11 * 512, 0);
  d.mask = amfm::decodeTrack(bits.data(), pll.bits(), 11, track, d.data.data());
  return d;
}

// Flux byte stream for writing an MFM track (as a host would send it).
static Bytes writeStream(const Bytes &mfm, bool precomp, uint32_t seed) {
  std::mt19937 g(seed);
  Bytes s;
  double prev = 0;
  uint8_t b[8];
  for (uint32_t i = 0; i < amfm::DD_TRACK_CELLS; i++) {
    if (!amfm::getBit(mfm.data(), i)) continue;
    double t = (i + 0.5) * 48.0 + (precomp ? ((int)(g() % 3) - 1) * 3.36 : 0.0);
    long d = lround(t - prev);
    prev += d;
    s.insert(s.end(), b, b + gwflux::putInterval(b, (uint32_t)d));
  }
  s.insert(s.end(), b, b + gwflux::putInterval(b, 2400));  // usb.py's 100 us dummy flux
  s.push_back(0);
  return s;
}

static void ibmSelectMotor(Rig &r) {
  r.ok({CMD_SET_BUS_TYPE, 3, BUS_IBMPC});
  r.ok({CMD_SELECT, 3, 0});
  r.ok({CMD_MOTOR, 4, 0, 1});
}

// ---------------------------------------------------------------------------------- commands

void test_get_info_firmware_layout() {
  Rig r(testA());
  r.ok({CMD_GET_INFO, 3, 0});
  Bytes i = r.take(32);
  TEST_ASSERT_EQUAL_UINT8(1, i[0]);    // major
  TEST_ASSERT_EQUAL_UINT8(8, i[1]);    // minor
  TEST_ASSERT_EQUAL_UINT8(1, i[2]);    // main firmware
  TEST_ASSERT_EQUAL_UINT8(22, i[3]);   // max_cmd
  TEST_ASSERT_EQUAL_UINT32(24000000, i[4] | (i[5] << 8) | (i[6] << 16) | ((uint32_t)i[7] << 24));
  TEST_ASSERT_EQUAL_UINT8(4, i[8]);    // V4.1
  TEST_ASSERT_EQUAL_UINT8(2, i[9]);
  TEST_ASSERT_EQUAL_UINT8(0, i[10]);   // Full Speed
  TEST_ASSERT_EQUAL_UINT16(240, i[12] | (i[13] << 8));
  TEST_ASSERT_TRUE(r.t.host.empty());
}

void test_bad_commands() {
  Rig r(testA());
  r.ok({CMD_UPDATE, 2}, ACK_BAD_COMMAND);
  r.ok({99, 2}, ACK_BAD_COMMAND);
  r.ok({CMD_GET_INFO, 2}, ACK_BAD_COMMAND);      // wrong length
  r.ok({CMD_GET_INFO, 3, 5}, ACK_BAD_COMMAND);   // unknown index
  r.ok({CMD_SWITCH_FW_MODE, 3, 0}, ACK_BAD_COMMAND);
  r.ok({CMD_TEST_MODE, 2}, ACK_BAD_COMMAND);
  r.ok({CMD_HEAD, 3, 2}, ACK_BAD_COMMAND);
  r.ok({CMD_SET_BUS_TYPE, 3, 3}, ACK_BAD_COMMAND);
  r.ok({CMD_GET_INFO, 3, 0});                    // still in sync
  r.take(32);
}

void test_units_and_bus() {
  Rig r(testA());
  r.ok({CMD_SELECT, 3, 0}, ACK_NO_BUS);
  r.ok({CMD_MOTOR, 4, 0, 1}, ACK_NO_BUS);
  r.ok({CMD_SET_BUS_TYPE, 3, BUS_IBMPC});
  r.ok({CMD_SELECT, 3, 2}, ACK_BAD_UNIT);
  r.ok({CMD_SELECT, 3, 1});  // drive B is our drive too
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(34));  // latched at power-up, as a real drive
  r.ok({CMD_SET_BUS_TYPE, 3, BUS_SHUGART});
  r.ok({CMD_SELECT, 3, 3});
  r.ok({CMD_SELECT, 3, 4}, ACK_BAD_UNIT);
  r.ok({CMD_MOTOR, 4, 2, 1});  // Shugart: one shared motor line
  r.ok({CMD_GET_INFO, 3, 7});
  Bytes info = r.take(32);
  TEST_ASSERT_EQUAL_HEX32(2, info[0] & 2);  // motor on for the selected unit 3 too
  r.ok({CMD_SEEK, 3, 0});
  r.ok({CMD_DESELECT, 2});
  r.ok({CMD_SEEK, 3, 1}, ACK_NO_UNIT);
}

void test_params() {
  Rig r(testA());
  r.ok({CMD_GET_PARAMS, 4, 0, 16});
  Bytes d = r.take(16);
  const uint16_t factory[8] = {10, 10000, 15, 750, 10000, 100, 1000, 200};
  for (int i = 0; i < 8; i++) TEST_ASSERT_EQUAL_UINT16(factory[i], d[2 * i] | (d[2 * i + 1] << 8));
  // FloppyBridge writes only the first 10 bytes.
  r.ok({CMD_SET_PARAMS, 13, 0, 10, 0, 0xB8, 0x0B, 15, 0, 10, 0, 0x10, 0x27});
  r.ok({CMD_GET_PARAMS, 4, 0, 16});
  d = r.take(16);
  TEST_ASSERT_EQUAL_UINT16(3000, d[2] | (d[3] << 8));
  TEST_ASSERT_EQUAL_UINT16(10, d[6] | (d[7] << 8));
  TEST_ASSERT_EQUAL_UINT16(1000, d[12] | (d[13] << 8));  // untouched tail
  r.ok({CMD_GET_PARAMS, 4, 0, 17}, ACK_BAD_COMMAND);
  r.ok({CMD_RESET, 2});
  r.ok({CMD_GET_PARAMS, 4, 0, 4});
  d = r.take(4);
  TEST_ASSERT_EQUAL_UINT16(10000, d[2] | (d[3] << 8));
}

// ---------------------------------------------------------------- FloppyBridge open sequence

void test_floppybridge_open_and_disk_change() {
  Rig r(testA());
  r.ok({CMD_GET_INFO, 3, 0});
  r.take(32);
  r.ok({CMD_RESET, 2});
  r.ok({CMD_GET_PARAMS, 4, 0, 10});
  r.take(10);
  r.ok({CMD_SET_BUS_TYPE, 3, BUS_IBMPC});
  // checkPins: DSKCHG is probed -> supported. Writable disk, latch still set from power-up.
  r.ok({CMD_SELECT, 3, 0});
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(28));
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(34));
  r.ok({CMD_DESELECT, 2});
  // findTrack0
  r.ok({CMD_SET_PARAMS, 13, 0, 10, 0, 0xB8, 0x0B, 15, 0, 0xEE, 0x02, 0x10, 0x27});
  r.ok({CMD_SELECT, 3, 0});
  r.ok({CMD_SEEK, 3, 0});
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(26));  // TRK0 asserted
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(34));  // no step happened (already at 0)
  // getDiskChangeStatus(true) at cylinder 0: NoClickStep clears the latch.
  r.ok({CMD_NOCLICK_STEP, 2});
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(34));
  TEST_ASSERT_EQUAL_UINT32(1, r.d.steps);

  // Eject: latch set, write-protect reads asserted, NoClickStep can't clear it.
  r.d.eject();
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(34));
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(28));
  r.ok({CMD_NOCLICK_STEP, 2});
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(34));
  // Insert: still latched until the next step.
  r.d.insert();
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(34));
  r.ok({CMD_NOCLICK_STEP, 2});
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(34));
  // Away from cylinder 0, FloppyBridge seeks +/-1 instead; any real step clears it too.
  r.d.eject();
  r.d.insert();
  r.ok({CMD_SEEK, 3, 1});
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(34));
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(26));
  // A deselected drive's outputs float high.
  r.d.eject();
  r.ok({CMD_DESELECT, 2});
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(34));
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(28));
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(26));
  r.ok({CMD_GET_PIN, 3, 33}, ACK_BAD_PIN);
  TEST_ASSERT_TRUE(r.t.host.empty());  // no level byte after BadPin
}

// ------------------------------------------------------------------------------ gw read/write

// The whole of `gw read --format amiga.amigados`: RPM check, then 160 tracks at 1.1 revs.
static void gwReadAll(Rig &r, Bytes &out) {
  ibmSelectMotor(r);
  r.ok(cat({{CMD_READ_FLUX, 8}, u32(0), {3, 0}}));  // read_track(2)
  Decoded rpm = decodeStream(r.takeStream(), 0);
  TEST_ASSERT_EQUAL_UINT32(3, rpm.index.size());
  TEST_ASSERT_EQUAL_UINT32(4800000, rpm.index[1]);  // 200 ms at 24 MHz
  r.ok({CMD_GET_FLUX_STATUS, 2});

  out.assign(amfm::DD_IMAGE_BYTES, 0);
  for (int t = 0; t < amfm::TRACKS; t++) {
    r.ok({CMD_SEEK, 3, (uint8_t)(t / 2)});
    TEST_ASSERT_EQUAL_UINT8(t / 2 == 0 ? 0 : 1, r.pin(26));
    r.ok({CMD_HEAD, 3, (uint8_t)(t & 1)});
    r.ok(cat({{CMD_READ_FLUX, 8}, u32(5280000), {3, 0}}));
    Decoded d = decodeStream(r.takeStream(), t);
    TEST_ASSERT_EQUAL_INT32(11, r.rec.ev.back().c);  // 1.1 revolutions
    r.ok({CMD_GET_FLUX_STATUS, 2});
    char m[24];
    snprintf(m, sizeof m, "track %d", t);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(0x7FF, d.mask, m);
    memcpy(out.data() + amfm::trackOffset(t, 11), d.data.data(), 11 * 512);
  }
  r.ok({CMD_MOTOR, 4, 0, 0});
  r.ok({CMD_DESELECT, 2});
}

void test_gw_read_whole_disk_matches_adf() {
  Bytes img = testA();
  Rig r(img);
  Bytes got;
  gwReadAll(r, got);
  TEST_ASSERT_EQUAL_MEMORY(img.data(), got.data(), img.size());
  TEST_ASSERT_EQUAL_INT(161, r.rec.count(Ev::ReadFlux));
}

void test_gw_read_with_usb_backpressure() {
  Bytes img = randomImage(1);
  Rig r(img);
  r.t.writeLimit = 7;  // the USB FIFO takes only a few bytes at a time
  Bytes got;
  gwReadAll(r, got);
  TEST_ASSERT_EQUAL_MEMORY(img.data(), got.data(), img.size());
}

void test_floppybridge_read_forms() {
  Bytes img = randomImage(2);
  Rig r(img);
  ibmSelectMotor(r);
  r.ok({CMD_SEEK, 3, 30});
  r.ok({CMD_HEAD, 3, 1});
  const int t = 61;
  // Index-aligned: max_index=1, linger 259.2 ms (12-byte form).
  r.ok(cat({{CMD_READ_FLUX, 12}, u32(0), {1, 0}, u32(6220800)}));
  Decoded d = decodeStream(r.takeStream(), t);
  TEST_ASSERT_EQUAL_HEX32(0x7FF, d.mask);
  // The 259 ms linger is longer than a revolution, so a second index arrives while lingering.
  TEST_ASSERT_EQUAL_UINT32(2, d.index.size());
  TEST_ASSERT_EQUAL_UINT32(4800000, d.index[1]);
  TEST_ASSERT_EQUAL_MEMORY(img.data() + amfm::trackOffset(t, 11), d.data.data(), 11 * 512);
  // Learnt speed: 259.2 ms by time, no index needed.
  r.ok(cat({{CMD_READ_FLUX, 12}, u32(6220800), {0, 0}, u32(0)}));
  d = decodeStream(r.takeStream(), t);
  TEST_ASSERT_EQUAL_HEX32(0x7FF, d.mask);
  TEST_ASSERT_TRUE(r.rec.ev.back().type == Ev::ReadFlux);
  TEST_ASSERT_EQUAL_INT32(13, r.rec.ev.back().c);  // 259.2 ms = 1.3 revolutions
  // Density probe on insert: until the first index, linger ~0.
  r.ok(cat({{CMD_READ_FLUX, 12}, u32(0), {1, 0}, u32(1)}));
  d = decodeStream(r.takeStream(), t);
  TEST_ASSERT_EQUAL_UINT32(1, d.index.size());
  r.ok({CMD_GET_FLUX_STATUS, 2});
}

// "opt jitter": transitions move off the 48-tick cell grid by up to 1 tick, and the track still
// decodes. Off again: every interval is a whole number of cells.
void test_jitter_option() {
  Bytes img = randomImage(3);
  Rig r(img);
  ibmSelectMotor(r);
  auto offGrid = [](const Bytes &s) {
    int n = 0;
    bool first = true;
    gwflux::parse(
        s.data(), s.size(),
        [&](uint32_t t) {
          if (!first && t % 48 != 0) n++;
          first = false;
        },
        [](uint32_t) {});
    return n;
  };
  for (int pass = 0; pass < 3; pass++) {
    const bool on = pass == 1;
    r.dev.setJitter(on);
    TEST_ASSERT_EQUAL(on, r.dev.jitter());
    r.ok(cat({{CMD_READ_FLUX, 8}, u32(5280000), {0, 0}}));
    Bytes s = r.takeStream();
    Decoded d = decodeStream(s, 0);
    TEST_ASSERT_EQUAL_HEX32(0x7FF, d.mask);
    TEST_ASSERT_EQUAL_MEMORY(img.data(), d.data.data(), 11 * 512);
    if (on) TEST_ASSERT_TRUE(offGrid(s) > 1000);
    else TEST_ASSERT_EQUAL_INT(0, offGrid(s));
    r.ok({CMD_GET_FLUX_STATUS, 2});
  }
}

void test_reads_without_disk_or_motor() {
  Rig r(testA());
  ibmSelectMotor(r);
  r.d.eject();
  r.ok(cat({{CMD_READ_FLUX, 8}, u32(0), {3, 0}}));
  TEST_ASSERT_EQUAL_UINT32(1, r.takeStream().size());  // just the terminator, at once
  r.ok({CMD_GET_FLUX_STATUS, 2}, ACK_NO_INDEX);
  // Time-limited read of a silent drive: no flux, Okay.
  r.ok(cat({{CMD_READ_FLUX, 8}, u32(1000000), {0, 0}}));
  Decoded d = decodeStream(r.takeStream(), 0);
  TEST_ASSERT_EQUAL_UINT32(0, d.index.size());
  r.ok({CMD_GET_FLUX_STATUS, 2});
  // Disk in but motor off: no rotation, no index.
  r.d.insert();
  r.ok({CMD_MOTOR, 4, 0, 0});
  r.ok(cat({{CMD_READ_FLUX, 8}, u32(0), {1, 0}}));
  r.takeStream();
  r.ok({CMD_GET_FLUX_STATUS, 2}, ACK_NO_INDEX);
}

void test_write_updates_only_changed_sectors() {
  Bytes img = randomImage(3);
  Rig r(img);
  ibmSelectMotor(r);
  r.ok({CMD_SEEK, 3, 41});
  r.ok({CMD_HEAD, 3, 1});
  const int t = 83;
  Bytes trk(img.begin() + amfm::trackOffset(t, 11), img.begin() + amfm::trackOffset(t + 1, 11));
  trk[3 * 512 + 10] ^= 0xFF;
  trk[7 * 512 + 500] ^= 0x55;
  Bytes mfm(amfm::DD_TRACK_CELLS / 8);
  TEST_ASSERT_TRUE(amfm::encodeTrack(trk.data(), 11, t, mfm.data(), amfm::DD_TRACK_CELLS));

  r.ok({CMD_WRITE_FLUX, 4, 1, 0});  // FloppyBridge: cue at index, don't terminate at index
  r.send(writeStream(mfm, true, 4));
  TEST_ASSERT_EQUAL_HEX8(0, r.take(1)[0]);  // status byte
  r.ok({CMD_GET_FLUX_STATUS, 2});
  TEST_ASSERT_EQUAL_UINT32(2, r.d.sectorWrites);
  TEST_ASSERT_EQUAL_MEMORY(trk.data(), r.d.img.data() + amfm::trackOffset(t, 11), trk.size());
  const Event &w = r.rec.ev.back();
  TEST_ASSERT_TRUE(w.type == Ev::WriteFlux);
  TEST_ASSERT_EQUAL_HEX32(0x7FF, w.d);
  TEST_ASSERT_EQUAL_HEX32((1u << 3) | (1u << 7), w.e);

  // Read-back verify sees the new data.
  r.ok(cat({{CMD_READ_FLUX, 8}, u32(5280000), {3, 0}}));
  Decoded d = decodeStream(r.takeStream(), t);
  TEST_ASSERT_EQUAL_MEMORY(trk.data(), d.data.data(), trk.size());

  // Writing the same data again changes nothing.
  r.ok({CMD_WRITE_FLUX, 4, 1, 1});
  r.send(writeStream(mfm, false, 5));
  TEST_ASSERT_EQUAL_HEX8(0, r.take(1)[0]);
  TEST_ASSERT_EQUAL_UINT32(2, r.d.sectorWrites);
}

void test_write_protect_and_no_disk() {
  Rig r(testA());
  ibmSelectMotor(r);
  r.d.wp = true;
  r.ok({CMD_WRITE_FLUX, 4, 1, 0}, ACK_WRPROT);  // no data phase follows
  r.ok({CMD_GET_FLUX_STATUS, 2}, ACK_WRPROT);
  r.ok(cat({{CMD_ERASE_FLUX, 6}, u32(5280000)}), ACK_WRPROT);
  r.d.wp = false;
  r.d.eject();
  r.ok({CMD_WRITE_FLUX, 4, 1, 0}, ACK_WRPROT);
}

void test_erase_blanks_only_the_ram_copy() {
  Bytes img = randomImage(6);
  Rig r(img);
  ibmSelectMotor(r);
  r.ok({CMD_SEEK, 3, 2});
  const uint64_t t0 = r.p.now;
  r.ok(cat({{CMD_ERASE_FLUX, 6}, u32(5280000)}));
  TEST_ASSERT_EQUAL_HEX8(0, r.take(1)[0]);
  TEST_ASSERT_TRUE(r.p.now - t0 >= 220000);  // took the erase time
  r.ok(cat({{CMD_READ_FLUX, 8}, u32(5280000), {3, 0}}));
  TEST_ASSERT_EQUAL_HEX32(0, decodeStream(r.takeStream(), 4).mask);  // blank
  TEST_ASSERT_EQUAL_MEMORY(img.data(), r.d.img.data(), img.size());  // image untouched
  r.d.eject();  // a disk change brings the real data back
  r.d.insert();
  r.ok(cat({{CMD_READ_FLUX, 8}, u32(5280000), {3, 0}}));
  TEST_ASSERT_EQUAL_HEX32(0x7FF, decodeStream(r.takeStream(), 4).mask);
}

// ---------------------------------------------------------------------- mechanics and timing

void test_seek_steps_recalibration_and_limits() {
  Rig r(testA());
  ibmSelectMotor(r);
  const uint64_t t0 = r.p.now;
  r.ok({CMD_SEEK, 3, 40});
  TEST_ASSERT_EQUAL_UINT32(40, r.d.steps);
  TEST_ASSERT_TRUE(r.p.now - t0 >= 40 * 10000u);  // factory 10 ms per step
  TEST_ASSERT_EQUAL_UINT8(1, r.pin(26));
  r.ok({CMD_SEEK, 3, 0xFF}, ACK_BAD_CYLINDER);  // -1
  r.ok({CMD_SEEK, 4, 0x2C, 0x01}, ACK_BAD_CYLINDER);  // 300
  // After Reset the head position is unknown: the next seek recalibrates from where it is.
  r.ok({CMD_RESET, 2});
  ibmSelectMotor(r);
  r.ok({CMD_GET_INFO, 3, 7});
  TEST_ASSERT_EQUAL_HEX8(0, r.take(32)[0] & 1);  // cylinder not valid
  r.ok({CMD_SEEK, 3, 5});
  TEST_ASSERT_EQUAL_UINT32(40 + 40 + 5, r.d.steps);
  r.ok({CMD_GET_INFO, 3, 7});
  Bytes i = r.take(32);
  TEST_ASSERT_EQUAL_HEX8(3, i[0]);  // cylinder valid, motor on
  TEST_ASSERT_EQUAL_UINT8(5, i[4]);
  // NoClickStep from cylinder 5: seeks to 0 first, then one ignored outward step.
  r.ok({CMD_NOCLICK_STEP, 2});
  TEST_ASSERT_EQUAL_UINT32(85 + 5 + 1, r.d.steps);
  TEST_ASSERT_EQUAL_UINT8(0, r.pin(26));
}

// SeekStart comes before the first step pulse, Seek after the last; none without steps.
struct StepOrder : Recorder {
  MockDrive *d = nullptr;
  std::vector<uint32_t> stepsAt;  // the drive's step count when each event came
  void event(const Event &e) override {
    Recorder::event(e);
    stepsAt.push_back(d->steps);
  }
};

void test_seek_start_event() {
  Rig r(testA());
  StepOrder so;
  so.d = &r.d;
  Device dev(r.t, r.d, r.p,
             Buffers{r.tb.data(), r.tb.size(), r.sec.data(), r.sec.size(), r.fin.data(), r.fin.size(),
                     r.pll.data(), r.pll.size()},
             &so);
  auto send = [&](const Bytes &c) {
    r.t.in.insert(r.t.in.end(), c.begin(), c.end());
    for (int i = 0; i < 2000000 && (dev.busy() || !r.t.in.empty()); i++) dev.process();
    r.t.host.clear();
  };
  auto find = [&](Ev t, size_t from) {
    for (size_t i = from; i < so.ev.size(); i++)
      if (so.ev[i].type == t) return i;
    return so.ev.size();
  };
  send({CMD_SET_BUS_TYPE, 3, BUS_IBMPC});
  send({CMD_SELECT, 3, 0});
  send({CMD_SET_PARAMS, 13, 0, 10, 0, 0xB8, 0x0B, 15, 0, 10, 0, 0x10, 0x27});  // 3000 us steps
  send({CMD_MOTOR, 4, 0, 1});
  // The first seek recalibrates from the power-up position, cylinder 0: no steps, no SeekStart.
  size_t at = so.ev.size();
  send({CMD_SEEK, 3, 10});
  size_t s = find(Ev::SeekStart, at), k = find(Ev::Seek, at);
  TEST_ASSERT_TRUE(s < k && k < so.ev.size());
  TEST_ASSERT_EQUAL_INT32(0, so.ev[s].a);
  TEST_ASSERT_EQUAL_INT32(10, so.ev[s].b);
  TEST_ASSERT_EQUAL_INT32(10, so.ev[s].c);
  TEST_ASSERT_EQUAL_UINT32(3000, so.ev[s].d);
  TEST_ASSERT_EQUAL_UINT32(0, so.stepsAt[s]);   // before any step
  TEST_ASSERT_EQUAL_UINT32(10, so.stepsAt[k]);  // after all of them
  // Back out: from 10 to 3.
  at = so.ev.size();
  send({CMD_SEEK, 3, 3});
  s = find(Ev::SeekStart, at);
  TEST_ASSERT_TRUE(s < so.ev.size());
  TEST_ASSERT_EQUAL_INT32(10, so.ev[s].a);
  TEST_ASSERT_EQUAL_INT32(3, so.ev[s].b);
  TEST_ASSERT_EQUAL_INT32(7, so.ev[s].c);
  TEST_ASSERT_EQUAL_UINT32(10, so.stepsAt[s]);
  // The same cylinder: no steps, no events.
  at = so.ev.size();
  send({CMD_SEEK, 3, 3});
  TEST_ASSERT_EQUAL(so.ev.size(), find(Ev::SeekStart, at));
  TEST_ASSERT_EQUAL(so.ev.size(), find(Ev::Seek, at));
  // After Reset the next seek recalibrates: SeekStart 3 -> 0 first, then the seek itself.
  send({CMD_RESET, 2});
  send({CMD_SET_BUS_TYPE, 3, BUS_IBMPC});
  send({CMD_SELECT, 3, 0});
  send({CMD_MOTOR, 4, 0, 1});
  at = so.ev.size();
  send({CMD_SEEK, 3, 2});
  s = find(Ev::SeekStart, at);
  TEST_ASSERT_TRUE(s < so.ev.size());
  TEST_ASSERT_EQUAL_INT32(3, so.ev[s].a);
  TEST_ASSERT_EQUAL_INT32(0, so.ev[s].b);
  TEST_ASSERT_EQUAL_INT32(3, so.ev[s].c);
  k = find(Ev::Seek, s);
  TEST_ASSERT_EQUAL_UINT32(so.stepsAt[s] + 3, so.stepsAt[k]);
  size_t s2 = find(Ev::SeekStart, s + 1);
  TEST_ASSERT_TRUE(k < s2 && s2 < so.ev.size());
  TEST_ASSERT_EQUAL_INT32(0, so.ev[s2].a);
  TEST_ASSERT_EQUAL_INT32(2, so.ev[s2].b);
  // NoClickStep at cylinder 0: one ignored outward pulse, and no SeekStart for it.
  send({CMD_SEEK, 3, 0});
  at = so.ev.size();
  const uint32_t steps0 = r.d.steps;
  send({CMD_NOCLICK_STEP, 2});
  TEST_ASSERT_EQUAL_UINT32(steps0 + 1, r.d.steps);
  TEST_ASSERT_EQUAL(so.ev.size(), find(Ev::SeekStart, at));
  TEST_ASSERT_TRUE(find(Ev::NoClickStep, at) < so.ev.size());
  // Every step pulse but NoClickStep's was announced by a SeekStart.
  uint32_t announced = 0;
  for (const Event &e : so.ev)
    if (e.type == Ev::SeekStart) announced += e.c;
  TEST_ASSERT_EQUAL_UINT32(r.d.steps - 1, announced);
}

void test_motor_delay_and_watchdog() {
  Rig r(testA());
  r.ok({CMD_SET_BUS_TYPE, 3, BUS_IBMPC});
  r.ok({CMD_SELECT, 3, 0});
  uint64_t t0 = r.p.now;
  r.ok({CMD_MOTOR, 4, 0, 1});
  TEST_ASSERT_TRUE(r.p.now - t0 >= 750000);  // factory motor_delay
  t0 = r.p.now;
  r.ok({CMD_MOTOR, 4, 0, 1});                // already on: no delay
  TEST_ASSERT_TRUE(r.p.now - t0 < 1000);
  r.p.now += 9900000;
  r.dev.process();
  TEST_ASSERT_EQUAL_INT(0, r.rec.count(Ev::Watchdog));
  r.p.now += 200000;  // 10.1 s without a command
  r.dev.process();
  TEST_ASSERT_EQUAL_INT(1, r.rec.count(Ev::Watchdog));
  r.ok({CMD_GET_INFO, 3, 8});
  TEST_ASSERT_EQUAL_HEX8(0, r.take(32)[0] & 2);  // motor off
  r.ok({CMD_GET_INFO, 3, 7}, ACK_NO_UNIT);        // deselected
}

void test_comms_reset_aborts_a_stream() {
  Rig r(testA());
  ibmSelectMotor(r);
  r.t.in.insert(r.t.in.end(), {CMD_READ_FLUX, 8, 0, 0, 0, 0, 0, 0});  // never ends
  for (int i = 0; i < 50; i++) r.dev.process();
  TEST_ASSERT_TRUE(r.dev.busy());
  TEST_ASSERT_TRUE(r.t.host.size() > 1000);
  r.dev.requestCommsReset();
  r.dev.process();
  TEST_ASSERT_FALSE(r.dev.busy());
  TEST_ASSERT_EQUAL_INT(1, r.t.clears);
  r.t.host.clear();  // the host empties its input buffer too
  r.ok({CMD_GET_INFO, 3, 0});
  r.take(32);
  TEST_ASSERT_TRUE(r.t.host.empty());
}

void test_source_and_sink_bytes() {
  Rig r(testA());
  const uint32_t seed = 0x12345678, n = 5000;
  Bytes data;
  uint32_t x = seed;
  for (uint32_t i = 0; i < n; i++) { data.push_back((uint8_t)x); x = ssRandNext(x); }
  r.ok(cat({{CMD_SINK_BYTES, 10}, u32(n), u32(seed)}));
  r.send(data);
  TEST_ASSERT_EQUAL_HEX8(0, r.take(1)[0]);
  r.ok(cat({{CMD_SOURCE_BYTES, 10}, u32(n), u32(seed)}));
  TEST_ASSERT_EQUAL_MEMORY(data.data(), r.take(n).data(), n);
  r.ok({CMD_GET_INFO, 3, 1});
  Bytes bw = r.take(32);
  TEST_ASSERT_EQUAL_UINT32(n, bw[0] | (bw[1] << 8) | (bw[2] << 16));
  TEST_ASSERT_TRUE((bw[4] | bw[5] | bw[6] | bw[7]) != 0);  // usecs never zero
  data[100] ^= 1;
  r.ok(cat({{CMD_SINK_BYTES, 10}, u32(n), u32(seed)}));
  r.send(data);
  TEST_ASSERT_EQUAL_HEX8(ACK_BAD_COMMAND, r.take(1)[0]);
}

// Index-terminated reads (gw's 12-byte form, max_index 3) end for every rotational start point.
void test_index_terminated_read_always_ends() {
  Rig r(testA());
  ibmSelectMotor(r);
  r.ok({CMD_SEEK, 3, 74});
  r.ok({CMD_HEAD, 3, 1});
  for (uint32_t i = 0; i < 400; i++) {
    r.p.now += 997 + i * 13;  // a different start point each time
    r.ok(cat({{CMD_READ_FLUX, 12}, u32(0), {3, 0}, u32(12000)}));
    char m[48];
    snprintf(m, sizeof m, "read %u at %llu us", (unsigned)i, (unsigned long long)r.p.now);
    auto z = std::find(r.t.host.begin(), r.t.host.end(), 0);
    TEST_ASSERT_TRUE_MESSAGE(z != r.t.host.end(), m);
    r.t.host.erase(r.t.host.begin(), z + 1);
    r.ok({CMD_GET_FLUX_STATUS, 2});
  }
}

// Greaseweazle sends the ACK separately, then flushes the stream only at its end.
void test_stream_flushed_only_at_its_end() {
  Rig r(testA());
  ibmSelectMotor(r);
  r.ok({CMD_SEEK, 3, 5});
  r.t.flushAt.clear();
  r.t.host.clear();
  r.t.writeLimit = 700;  // the link takes the stream in pieces, as the USB ring does
  r.send(cat({{CMD_READ_FLUX, 12}, u32(0), {3, 0}, u32(12000)}));
  TEST_ASSERT_TRUE(r.t.host.size() > 100000);
  TEST_ASSERT_EQUAL_size_t(2, r.t.flushAt.size());
  TEST_ASSERT_EQUAL_size_t(2, r.t.flushAt[0]);
  TEST_ASSERT_EQUAL_size_t(r.t.host.size(), r.t.flushAt[1]);
  TEST_ASSERT_EQUAL_UINT8(0, r.t.host.back());
}

// --------------------------------------------------------------------------- stall timeout

static int countEv(Rig &r, Ev t, int32_t a) {
  int n = 0;
  for (auto &e : r.rec.ev) n += e.type == t && e.a == a;
  return n;
}

// The host stops reading part-way through a stream (closed, crashed): after STALL_US the rest is
// dropped and the drive takes commands again. A shorter pause is just a slow host.
void test_stall_drops_output_the_host_never_takes() {
  Rig r(testA());
  ibmSelectMotor(r);
  r.t.writeLimit = 0;  // the host has stopped reading
  r.t.in.insert(r.t.in.end(), {CMD_READ_FLUX, 8, 0, 0, 0, 0, 3, 0});
  for (int i = 0; i < 20; i++) r.dev.process();
  TEST_ASSERT_TRUE(r.dev.busy());
  r.p.now += Device::STALL_US - 100000;  // 2.9 s: still waiting
  r.dev.process();
  TEST_ASSERT_TRUE(r.dev.busy());
  TEST_ASSERT_EQUAL_INT(0, countEv(r, Ev::Abandoned, 0));
  r.p.now += 200000;
  r.dev.process();
  TEST_ASSERT_FALSE(r.dev.busy());
  TEST_ASSERT_EQUAL_INT(1, countEv(r, Ev::Abandoned, 0));
  TEST_ASSERT_EQUAL_INT(1, r.t.discards);
  // The next session: a command gets just its reply.
  r.t.writeLimit = SIZE_MAX;
  r.t.host.clear();
  r.ok({CMD_GET_INFO, 3, 0});
  r.take(32);
  TEST_ASSERT_TRUE(r.t.host.empty());
}

void test_slow_host_is_not_cut_off() {
  Rig r(testA());
  ibmSelectMotor(r);
  r.t.writeLimit = 0;
  r.t.in.insert(r.t.in.end(), {CMD_READ_FLUX, 8, 0, 0, 0, 0, 3, 0});
  for (int i = 0; i < 20; i++) r.dev.process();
  for (int k = 0; k < 5; k++) {  // reads a little every 2 s: never 3 s without progress
    r.p.now += 2000000;
    r.t.writeLimit = 100;
    r.dev.process();
    r.t.writeLimit = 0;
    r.dev.process();
  }
  TEST_ASSERT_EQUAL_INT(0, countEv(r, Ev::Abandoned, 0));
  r.t.writeLimit = SIZE_MAX;
  r.run();
  Bytes s = r.takeStream();
  TEST_ASSERT_EQUAL_UINT8(0, s.back());
}

// The host stops sending a WriteFlux part-way: the write is abandoned, nothing reaches the disk.
void test_stall_abandons_a_half_received_write() {
  Bytes img = randomImage(5);
  Rig r(img);
  ibmSelectMotor(r);
  r.ok({CMD_SEEK, 3, 10});
  const int t = 20;
  Bytes trk(img.begin() + amfm::trackOffset(t, 11), img.begin() + amfm::trackOffset(t + 1, 11));
  trk[100] ^= 0xFF;
  Bytes mfm(amfm::DD_TRACK_CELLS / 8);
  TEST_ASSERT_TRUE(amfm::encodeTrack(trk.data(), 11, t, mfm.data(), amfm::DD_TRACK_CELLS));
  Bytes ws = writeStream(mfm, true, 4);
  r.ok({CMD_WRITE_FLUX, 4, 1, 0});
  r.send(Bytes(ws.begin(), ws.begin() + ws.size() / 2));  // half, no terminator
  TEST_ASSERT_TRUE(r.dev.busy());
  r.p.now += Device::STALL_US + 1000;
  r.dev.process();
  TEST_ASSERT_FALSE(r.dev.busy());
  TEST_ASSERT_EQUAL_INT(1, countEv(r, Ev::Abandoned, 1));
  TEST_ASSERT_EQUAL_UINT32(0, r.d.sectorWrites);
  TEST_ASSERT_TRUE(r.t.host.empty());  // no status byte: nobody is listening
  r.ok({CMD_GET_INFO, 3, 0});
  r.take(32);
}

// A USB bus reset is a new session: as Greaseweazle's floppy_reset(), motors off, deselected.
void test_bus_reset_stops_motor_and_deselects() {
  Rig r(testA());
  ibmSelectMotor(r);
  TEST_ASSERT_TRUE(r.dev.status().motor);
  r.dev.requestCommsReset();  // clear comms leaves the drive running
  r.dev.process();
  TEST_ASSERT_TRUE(r.dev.status().motor);
  r.dev.requestBusReset();
  r.dev.process();
  TEST_ASSERT_FALSE(r.dev.status().motor);
  TEST_ASSERT_EQUAL_INT(-1, r.dev.status().unit);
  TEST_ASSERT_EQUAL_INT(1, countEv(r, Ev::CommsReset, 1));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_get_info_firmware_layout);
  RUN_TEST(test_bad_commands);
  RUN_TEST(test_units_and_bus);
  RUN_TEST(test_params);
  RUN_TEST(test_floppybridge_open_and_disk_change);
  RUN_TEST(test_gw_read_whole_disk_matches_adf);
  RUN_TEST(test_gw_read_with_usb_backpressure);
  RUN_TEST(test_floppybridge_read_forms);
  RUN_TEST(test_index_terminated_read_always_ends);
  RUN_TEST(test_stream_flushed_only_at_its_end);
  RUN_TEST(test_jitter_option);
  RUN_TEST(test_reads_without_disk_or_motor);
  RUN_TEST(test_write_updates_only_changed_sectors);
  RUN_TEST(test_write_protect_and_no_disk);
  RUN_TEST(test_erase_blanks_only_the_ram_copy);
  RUN_TEST(test_seek_steps_recalibration_and_limits);
  RUN_TEST(test_seek_start_event);
  RUN_TEST(test_motor_delay_and_watchdog);
  RUN_TEST(test_comms_reset_aborts_a_stream);
  RUN_TEST(test_stall_drops_output_the_host_never_takes);
  RUN_TEST(test_slow_host_is_not_cut_off);
  RUN_TEST(test_stall_abandons_a_half_received_write);
  RUN_TEST(test_bus_reset_stops_motor_and_deselects);
  RUN_TEST(test_source_and_sink_bytes);
  return UNITY_END();
}
