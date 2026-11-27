// Host unit tests for lib/GwUsb: USB enumeration, the CDC-ACM class requests (including
// Greaseweazle's 10000-baud "clear comms") and the byte-stream link, against a fake controller.
// Run:  pio test -e native
#include <unity.h>

#include <stdint.h>
#include <string.h>

#include <deque>
#include <string>
#include <vector>

#include "GwProtocol.h"
#include "GwUsb.h"

using Bytes = std::vector<uint8_t>;
using namespace gwusb;

void setUp() {}
void tearDown() {}

// ------------------------------------------------------------------------------ fake controller

// Models the controller at the level of Greaseweazle's usb_driver: queued OUT packets per
// endpoint, one IN transfer in flight per endpoint, and an event queue that process() drains
// one event at a time.
struct FakeHw : Hw {
  enum class E { Setup, Ep0Out, Ep0InDone, BulkOut, Reset, Enum };
  struct Event { E type; Bytes data; };
  std::deque<Event> events;
  std::deque<Bytes> rx[4];
  bool busy[4] = {};
  struct Transfer { uint8_t ep; Bytes data; };
  std::vector<Transfer> sent;
  std::vector<uint8_t> stalls, aborts;
  int address = -1;
  std::vector<std::pair<uint8_t, EpType>> eps;
  uint32_t maxTx = 512;

  bool process(Core &core) override {
    if (events.empty()) return false;
    Event e = events.front();
    events.pop_front();
    switch (e.type) {
      case E::Setup: rx[0].push_back(e.data); core.ep0Rx(true); break;
      case E::Ep0Out: rx[0].push_back(e.data); core.ep0Rx(false); break;
      case E::Ep0InDone: busy[0] = false; core.ep0TxDone(); break;
      case E::BulkOut: rx[EP_RX].push_back(e.data); break;
      case E::Reset:
        for (auto &q : rx) q.clear();
        for (bool &b : busy) b = false;
        core.busReset();
        break;
      case E::Enum: core.enumDone(); break;
    }
    return true;
  }
  void setAddress(uint8_t a) override { address = a; }
  void configureEp(uint8_t ep, EpType t, uint16_t) override { eps.push_back({ep, t}); }
  int rxReady(uint8_t ep) override { return rx[ep].empty() ? -1 : (int)rx[ep].front().size(); }
  void read(uint8_t ep, void *buf, uint32_t len) override {
    if (rx[ep].empty()) return;
    if (buf) memcpy(buf, rx[ep].front().data(), len);
    rx[ep].pop_front();
  }
  bool txReady(uint8_t ep) override { return !busy[ep]; }
  void write(uint8_t ep, const void *buf, uint32_t len) override {
    TEST_ASSERT_FALSE_MESSAGE(busy[ep], "write to a busy IN endpoint");
    TEST_ASSERT_TRUE_MESSAGE(len <= txMax(ep), "transfer larger than txMax");
    const uint8_t *p = (const uint8_t *)buf;
    sent.push_back({ep, Bytes(p, p + len)});
    busy[ep] = true;
  }
  uint32_t txMax(uint8_t ep) override { return ep == 0 ? 64 : maxTx; }
  void abortTx(uint8_t ep) override { aborts.push_back(ep); busy[ep] = false; }
  void stall(uint8_t ep) override { stalls.push_back(ep); }
  std::vector<uint8_t> unhalted;
  void clearHalt(uint8_t ep) override { unhalted.push_back(ep); }
};

struct Rig {
  FakeHw hw;
  Identity id;
  Core core;
  Link serial;
  int clears = 0, busResets = 0;
  gw::Device *dev = nullptr;  // when set, runs after every poll, as the firmware's task does

  Rig() : core(hw, ident()), serial(hw, core) {
    // Stands in for the protocol's comms reset, which ends by calling clear().
    serial.setClearCommsHandler(
        [](void *p, bool bus) {
          Rig *r = (Rig *)p;
          r->clears++;
          r->busResets += bus;
          r->serial.clear();
        },
        this);
    hw.events.push_back({FakeHw::E::Reset, {}});
    hw.events.push_back({FakeHw::E::Enum, {}});
    pollAll();
    clears = busResets = 0;
  }
  static Identity ident() {
    Identity i;
    i.manufacturer = "Retro Amiga Drive";
    i.serial = "GW0123456789AB";
    return i;
  }
  void pollAll() {
    for (int i = 0; i < 1000 && !hw.events.empty(); i++) {
      serial.poll();
      if (dev) dev->process();
    }
  }

  // One control transfer as a host does it. Returns the IN data; *stalled reports a STALL.
  Bytes control(uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t length,
                const Bytes &out = {}, bool *stalled = nullptr) {
    const size_t stallsBefore = hw.stalls.size();
    Bytes setup = {type, req, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)index,
                   (uint8_t)(index >> 8), (uint8_t)length, (uint8_t)(length >> 8)};
    hw.events.push_back({FakeHw::E::Setup, setup});
    for (size_t i = 0; i < out.size(); i += 64)
      hw.events.push_back({FakeHw::E::Ep0Out, Bytes(out.begin() + i,
                                                    out.begin() + std::min(out.size(), i + 64))});
    pollAll();
    Bytes in;
    if (type & 0x80) {
      // Data stage: collect packets until a short one or wLength bytes.
      for (int guard = 0; guard < 100; guard++) {
        if (hw.stalls.size() != stallsBefore) break;
        TEST_ASSERT_FALSE(hw.sent.empty());
        Bytes p = hw.sent.front().data;
        TEST_ASSERT_EQUAL_UINT8(0, hw.sent.front().ep);
        hw.sent.erase(hw.sent.begin());
        in.insert(in.end(), p.begin(), p.end());
        hw.events.push_back({FakeHw::E::Ep0InDone, {}});
        pollAll();
        if (p.size() < 64 || in.size() >= length) break;
      }
      if (hw.stalls.size() == stallsBefore) {  // status stage: zero-length OUT
        hw.events.push_back({FakeHw::E::Ep0Out, {}});
        pollAll();
      }
    } else if (hw.stalls.size() == stallsBefore) {
      // Status stage: the device sends a zero-length IN packet.
      TEST_ASSERT_EQUAL_size_t(1, hw.sent.size());
      TEST_ASSERT_EQUAL_size_t(0, hw.sent[0].data.size());
      hw.sent.clear();
      hw.events.push_back({FakeHw::E::Ep0InDone, {}});
      pollAll();
    }
    if (stalled) *stalled = hw.stalls.size() != stallsBefore;
    else TEST_ASSERT_EQUAL_size_t_MESSAGE(stallsBefore, hw.stalls.size(), "unexpected STALL");
    TEST_ASSERT_TRUE(hw.sent.empty());
    return in;
  }

  void configure() {
    control(0x00, 5, 7, 0, 0);  // SET_ADDRESS 7
    control(0x00, 9, 1, 0, 0);  // SET_CONFIGURATION 1
  }
  void setBaud(uint32_t baud) {
    control(0x21, 0x20, 0, 0, 7, {(uint8_t)baud, (uint8_t)(baud >> 8), (uint8_t)(baud >> 16),
                                  (uint8_t)(baud >> 24), 0, 0, 8});
  }
  // Bulk IN transfers the device has started, collected as the host would (each completes).
  std::vector<Bytes> collect() {
    std::vector<Bytes> out;
    for (int guard = 0; guard < 10000; guard++) {
      if (hw.sent.empty()) {
        serial.poll();
        if (hw.sent.empty()) break;
      }
      TEST_ASSERT_EQUAL_UINT8(EP_TX, hw.sent.front().ep);
      out.push_back(hw.sent.front().data);
      hw.sent.erase(hw.sent.begin());
      hw.busy[EP_TX] = false;
    }
    return out;
  }
};

static std::string utf16(const Bytes &d) {
  std::string s;
  for (size_t i = 2; i + 1 < d.size(); i += 2) s += (char)d[i];
  return s;
}

// ------------------------------------------------------------------------------------- tests

void test_device_descriptor() {
  Rig r;
  Bytes d = r.control(0x80, 6, 0x0100, 0, 64);
  TEST_ASSERT_EQUAL_size_t(18, d.size());
  const uint8_t want[18] = {18, 1, 0x00, 0x02, 2, 0, 0, 64, 0x09, 0x12, 0x69, 0x4D,
                            0x00, 0x01, 1, 2, 3, 1};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, d.data(), 18);
  // Windows first asks for 8 bytes only.
  TEST_ASSERT_EQUAL_size_t(8, r.control(0x80, 6, 0x0100, 0, 8).size());
}

void test_configuration_descriptor() {
  Rig r;
  Bytes head = r.control(0x80, 6, 0x0200, 0, 9);
  TEST_ASSERT_EQUAL_size_t(9, head.size());
  TEST_ASSERT_EQUAL_UINT8(0x43, head[2]);
  TEST_ASSERT_EQUAL_UINT8(2, head[4]);  // two interfaces
  Bytes all = r.control(0x80, 6, 0x0200, 0, 255);  // 64 + 3 bytes
  TEST_ASSERT_EQUAL_size_t(0x43, all.size());
  size_t len;
  TEST_ASSERT_EQUAL_HEX8_ARRAY(Core::configDescriptor(&len), all.data(), 0x43);
  // Endpoints 0x81 (interrupt), 0x02 and 0x83 (bulk, 64 bytes), as Greaseweazle.
  int found = 0;
  for (size_t i = 0; i < all.size(); i += all[i]) {
    if (all[i + 1] != 5) continue;
    found++;
    if (all[i + 2] == 0x81) TEST_ASSERT_EQUAL_UINT8(3, all[i + 3]);
    else if (all[i + 2] == 0x02 || all[i + 2] == 0x83) TEST_ASSERT_EQUAL_UINT8(2, all[i + 3]);
    else TEST_FAIL_MESSAGE("unexpected endpoint");
  }
  TEST_ASSERT_EQUAL_INT(3, found);
}

void test_string_descriptors() {
  Rig r;
  Bytes lang = r.control(0x80, 6, 0x0300, 0, 255);
  TEST_ASSERT_EQUAL_size_t(4, lang.size());
  TEST_ASSERT_EQUAL_HEX8(0x09, lang[2]);
  TEST_ASSERT_EQUAL_HEX8(0x04, lang[3]);
  TEST_ASSERT_EQUAL_STRING("Retro Amiga Drive", utf16(r.control(0x80, 6, 0x0301, 0x409, 255)).c_str());
  Bytes prod = r.control(0x80, 6, 0x0302, 0x409, 255);
  TEST_ASSERT_EQUAL_UINT8(prod.size(), prod[0]);
  TEST_ASSERT_EQUAL_UINT8(3, prod[1]);
  TEST_ASSERT_EQUAL_STRING("Greaseweazle", utf16(prod).c_str());
  TEST_ASSERT_EQUAL_STRING("GW0123456789AB", utf16(r.control(0x80, 6, 0x0303, 0x409, 255)).c_str());
  bool stalled;
  r.control(0x80, 6, 0x0304, 0x409, 255, {}, &stalled);  // no such string
  TEST_ASSERT_TRUE(stalled);
  r.control(0x80, 6, 0x03EE, 0, 255, {}, &stalled);  // Microsoft OS descriptor: not supported
  TEST_ASSERT_TRUE(stalled);
}

void test_exact_64_byte_reply_ends_with_zlp() {
  // A 31-character serial string is exactly 64 bytes: the host asked for more, so the data
  // stage must end with a zero-length packet.
  FakeHw hw;
  Identity id;
  id.serial = "ABCDEFGHIJKLMNOPQRSTUVWXYZ01234";
  Core core(hw, id);
  Link serial(hw, core);
  hw.events.push_back({FakeHw::E::Setup, {0x80, 6, 3, 3, 0x09, 0x04, 255, 0}});
  while (serial.poll() || !hw.events.empty()) {}
  TEST_ASSERT_EQUAL_size_t(1, hw.sent.size());
  TEST_ASSERT_EQUAL_size_t(64, hw.sent[0].data.size());
  hw.events.push_back({FakeHw::E::Ep0InDone, {}});
  serial.poll();
  TEST_ASSERT_EQUAL_size_t(2, hw.sent.size());
  TEST_ASSERT_EQUAL_size_t(0, hw.sent[1].data.size());
}

void test_unsupported_requests_stall() {
  Rig r;
  bool stalled;
  r.control(0x80, 6, 0x0600, 0, 10, {}, &stalled);  // device qualifier: Full Speed only
  TEST_ASSERT_TRUE(stalled);
  r.control(0x21, 0x7f, 0, 0, 0, {}, &stalled);  // unknown class request
  TEST_ASSERT_TRUE(stalled);
  Bytes st = r.control(0x80, 0, 0, 0, 2);  // GET_STATUS still works afterwards
  TEST_ASSERT_EQUAL_size_t(2, st.size());
}

void test_address_and_configuration() {
  Rig r;
  TEST_ASSERT_FALSE(r.core.configured());
  TEST_ASSERT_EQUAL_size_t(0, r.serial.write((const uint8_t *)"x", 1));  // not configured yet
  r.configure();
  TEST_ASSERT_EQUAL_INT(7, r.hw.address);
  TEST_ASSERT_TRUE(r.core.configured());
  bool notify = false, out = false, in = false;
  for (auto &e : r.hw.eps) {
    notify |= e.first == 0x81 && e.second == EpType::Interrupt;
    out |= e.first == 0x02 && e.second == EpType::Bulk;
    in |= e.first == 0x83 && e.second == EpType::Bulk;
  }
  TEST_ASSERT_TRUE(notify && out && in);
  // A bus reset unconfigures the device and restarts the protocol.
  r.hw.events.push_back({FakeHw::E::Reset, {}});
  r.pollAll();
  TEST_ASSERT_FALSE(r.core.configured());
  TEST_ASSERT_EQUAL_INT(1, r.clears);
  TEST_ASSERT_EQUAL_INT(1, r.busResets);  // reported as a bus reset, not a clear comms
}

void test_line_coding_and_clear_comms() {
  Rig r;
  r.configure();
  r.setBaud(9600);  // the initial value: nothing happens
  TEST_ASSERT_EQUAL_INT(0, r.clears);
  r.setBaud(115200);
  TEST_ASSERT_EQUAL_INT(0, r.clears);
  Bytes lc = r.control(0xA1, 0x21, 0, 0, 7);
  TEST_ASSERT_EQUAL_size_t(7, lc.size());
  TEST_ASSERT_EQUAL_UINT32(115200, lc[0] | (lc[1] << 8) | (lc[2] << 16) | (lc[3] << 24));
  TEST_ASSERT_EQUAL_UINT8(8, lc[6]);
  r.setBaud(10000);  // gw's clear comms
  TEST_ASSERT_EQUAL_INT(1, r.clears);
  r.setBaud(10000);  // unchanged: not a new signal
  TEST_ASSERT_EQUAL_INT(1, r.clears);
  r.setBaud(9600);
  r.setBaud(10000);
  TEST_ASSERT_EQUAL_INT(2, r.clears);
  r.control(0x21, 0x22, 3, 0, 0);  // SET_CONTROL_LINE_STATE (DTR/RTS): ignored
  TEST_ASSERT_EQUAL_INT(2, r.clears);
}

void test_clear_comms_stops_poll_before_later_input() {
  Rig r;
  r.configure();
  // SET_LINE_CODING(10000) followed at once by a command the host sends afterwards.
  r.hw.events.push_back({FakeHw::E::Setup, {0x21, 0x20, 0, 0, 0, 0, 7, 0}});
  r.hw.events.push_back({FakeHw::E::Ep0Out, {0x10, 0x27, 0, 0, 0, 0, 8}});
  r.hw.events.push_back({FakeHw::E::BulkOut, {0, 3, 0}});
  r.serial.setClearCommsHandler([](void *p, bool) { ((Rig *)p)->clears++; }, &r);  // reset pending
  TEST_ASSERT_TRUE(r.serial.poll());
  TEST_ASSERT_EQUAL_INT(1, r.clears);
  for (int i = 0; i < 5; i++) r.serial.poll();  // held: the command stays in the controller
  TEST_ASSERT_EQUAL_size_t(1, r.hw.events.size());
  r.serial.clear();  // the protocol's comms reset
  r.pollAll();
  uint8_t b[8];
  TEST_ASSERT_EQUAL_size_t(3, r.serial.read(b, sizeof b));
}

void test_read_across_packets() {
  Rig r;
  r.configure();
  Bytes big(64);
  for (int i = 0; i < 64; i++) big[i] = (uint8_t)(i + 10);
  r.hw.events.push_back({FakeHw::E::BulkOut, {1, 2, 3}});
  r.hw.events.push_back({FakeHw::E::BulkOut, {}});  // a zero-length packet is skipped
  r.hw.events.push_back({FakeHw::E::BulkOut, big});
  r.pollAll();
  uint8_t b[100];
  TEST_ASSERT_EQUAL_size_t(2, r.serial.read(b, 2));
  TEST_ASSERT_EQUAL_UINT8(1, b[0]);
  TEST_ASSERT_EQUAL_size_t(40, r.serial.read(b, 40));
  TEST_ASSERT_EQUAL_UINT8(3, b[0]);
  TEST_ASSERT_EQUAL_UINT8(10, b[1]);
  TEST_ASSERT_EQUAL_size_t(25, r.serial.read(b, sizeof b));
  TEST_ASSERT_EQUAL_UINT8(73, b[24]);
  TEST_ASSERT_EQUAL_size_t(0, r.serial.read(b, sizeof b));
}

static Bytes seq(size_t n) {
  Bytes b(n);
  for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(i * 7 + 1);
  return b;
}

void test_write_packetising_and_zlp() {
  Rig r;
  r.configure();
  // Under one packet: held until flush, then one short packet.
  Bytes a = seq(10);
  TEST_ASSERT_EQUAL_size_t(10, r.serial.write(a.data(), a.size()));
  TEST_ASSERT_TRUE(r.collect().empty());
  r.serial.flush();
  auto t = r.collect();
  TEST_ASSERT_EQUAL_size_t(1, t.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(a.data(), t[0].data(), 10);

  // A reply that ends exactly on a packet boundary gets a zero-length packet.
  Bytes b = seq(128);
  r.serial.write(b.data(), b.size());
  r.serial.flush();
  t = r.collect();
  TEST_ASSERT_EQUAL_size_t(2, t.size());
  TEST_ASSERT_EQUAL_size_t(128, t[0].size());
  TEST_ASSERT_EQUAL_size_t(0, t[1].size());

  // A long stream: whole-packet transfers no larger than txMax, then the short remainder.
  r.hw.maxTx = 448;
  Bytes c = seq(1000);
  r.serial.write(c.data(), c.size());
  r.serial.flush();
  t = r.collect();
  Bytes got;
  for (size_t i = 0; i < t.size(); i++) {
    TEST_ASSERT_TRUE(t[i].size() <= 448);
    if (i + 1 < t.size()) TEST_ASSERT_EQUAL_size_t(0, t[i].size() % 64);
    got.insert(got.end(), t[i].begin(), t[i].end());
  }
  TEST_ASSERT_EQUAL_size_t(1000, got.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(c.data(), got.data(), 1000);
  TEST_ASSERT_EQUAL_size_t(1000 % 64, t.back().size());

  // A short-packet transport ends every host USB read with data. An exact multiple of its
  // payload size must not add a ZLP or lose bytes at a flush boundary.
  r.hw.maxTx = 63;
  Bytes d = seq(126);
  r.serial.write(d.data(), d.size());
  r.serial.flush();
  t = r.collect();
  TEST_ASSERT_EQUAL_size_t(2, t.size());
  TEST_ASSERT_EQUAL_size_t(63, t[0].size());
  TEST_ASSERT_EQUAL_size_t(63, t[1].size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(d.data(), t[0].data(), 63);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(d.data() + 63, t[1].data(), 63);
}

void test_write_backpressure() {
  Rig r;
  r.configure();
  // The host isn't reading: the ring fills and write() accepts no more.
  Bytes big = seq(10000);
  size_t n = 0;
  for (int i = 0; i < 10; i++) n += r.serial.write(big.data() + n, big.size() - n);
  TEST_ASSERT_TRUE(n < big.size());
  TEST_ASSERT_TRUE(n >= 4096);
  r.serial.flush();
  Bytes got;
  for (int i = 0; i < 100 && got.size() < big.size(); i++) {
    for (auto &x : r.collect()) got.insert(got.end(), x.begin(), x.end());
    n += r.serial.write(big.data() + n, big.size() - n);
    r.serial.flush();
  }
  for (auto &x : r.collect()) got.insert(got.end(), x.begin(), x.end());
  TEST_ASSERT_EQUAL_size_t(big.size(), got.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(big.data(), got.data(), big.size());
}

void test_clear_drops_everything_and_frees_a_stuck_transfer() {
  Rig r;
  r.configure();
  const size_t abortsBefore = r.hw.aborts.size();
  Bytes big = seq(3000);
  r.serial.write(big.data(), big.size());  // one transfer in flight, the rest queued
  TEST_ASSERT_FALSE(r.hw.txReady(EP_TX));
  r.hw.events.push_back({FakeHw::E::BulkOut, {9, 9, 9}});
  r.pollAll();
  r.serial.clear();  // the host closed the port mid-stream, then sent clear comms
  TEST_ASSERT_EQUAL_size_t(abortsBefore + 1, r.hw.aborts.size());
  TEST_ASSERT_TRUE(r.hw.txReady(EP_TX));
  TEST_ASSERT_EQUAL_size_t(0, r.serial.txQueued());
  uint8_t b[8];
  TEST_ASSERT_EQUAL_size_t(0, r.serial.read(b, sizeof b));
  // A new reply goes straight out.
  r.hw.sent.clear();
  r.serial.write((const uint8_t *)"\x00\x00", 2);
  r.serial.flush();
  auto t = r.collect();
  TEST_ASSERT_EQUAL_size_t(1, t.size());
  TEST_ASSERT_EQUAL_size_t(2, t[0].size());
  // A stream can also be cancelled between packets: reset the controller's output state
  // then, so the next session doesn't inherit pacing from the abandoned stream.
  TEST_ASSERT_TRUE(r.hw.txReady(EP_TX));
  r.serial.clear();
  TEST_ASSERT_EQUAL_size_t(abortsBefore + 2, r.hw.aborts.size());
}

// --------------------------------------------------------------- with the protocol on top

struct NoDisk : gw::Drive {
  bool present() override { return false; }
  bool writeProtected() override { return true; }
  bool hd() override { return false; }
  bool diskChangeLatched() override { return true; }
  void stepPulse() override {}
  uint32_t changeCount() override { return 0; }
  bool readTrack(int, uint8_t *) override { return false; }
  bool writeTrack(int, const uint8_t *, uint32_t, uint32_t *) override { return false; }
};
struct Clock : gw::Platform {
  uint32_t now = 0;
  uint32_t micros() override { return now; }
  void delayUs(uint32_t us) override { now += us; }
};

void test_flush_boundary_survives_a_busy_endpoint() {
  Rig r;
  r.configure();
  Bytes previous = seq(128), payload = seq(111);
  r.serial.write(previous.data(), previous.size());
  TEST_ASSERT_FALSE(r.hw.txReady(EP_TX));
  const uint8_t ack[] = {18, 0};
  r.serial.write(ack, sizeof ack);
  r.serial.flush();
  // A queued short ACK must not be combined with subsequently generated stream data.
  TEST_ASSERT_EQUAL_size_t(0, r.serial.write(payload.data(), payload.size()));
  r.hw.sent.clear();
  r.hw.busy[EP_TX] = false;  // the host collected the previous transfer
  r.serial.poll();
  TEST_ASSERT_EQUAL_size_t(1, r.hw.sent.size());
  TEST_ASSERT_EQUAL_size_t(2, r.hw.sent[0].data.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ack, r.hw.sent[0].data.data(), 2);
  TEST_ASSERT_EQUAL_size_t(payload.size(), r.serial.write(payload.data(), payload.size()));
  r.serial.flush();
  auto packets = r.collect();
  Bytes got;
  for (const auto &p : packets) got.insert(got.end(), p.begin(), p.end());
  TEST_ASSERT_EQUAL_size_t(payload.size() + 2, got.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(payload.data(), got.data() + 2, payload.size());
}

void test_source_ack_is_its_own_usb_packet() {
  for (uint32_t maxTx : {63u, 64u, 384u}) {
    Rig r;
    r.configure();
    r.hw.maxTx = maxTx;
    NoDisk d;
    Clock c;
    Bytes tb(25000), sec(22 * 512), fin(8192), pll(8192);
    gw::Device dev(r.serial, d, c,
                   {tb.data(), tb.size(), sec.data(), sec.size(), fin.data(), fin.size(), pll.data(), pll.size()});
    constexpr uint32_t count = 10003, seed = 0x12345679;
    r.hw.events.push_back({FakeHw::E::BulkOut,
                          {18, 10, (uint8_t)count, (uint8_t)(count >> 8), 0, 0,
                           0x79, 0x56, 0x34, 0x12}});
    std::vector<Bytes> packets;
    Bytes got;
    for (int guard = 0; guard < 1000 && got.size() < count + 2; guard++) {
      r.serial.poll();
      dev.process();
      for (const auto &p : r.collect()) {
        packets.push_back(p);
        got.insert(got.end(), p.begin(), p.end());
      }
    }
    TEST_ASSERT_EQUAL_size_t(count + 2, got.size());
    TEST_ASSERT_EQUAL_size_t(2, packets.front().size());
    TEST_ASSERT_EQUAL_HEX8(18, got[0]);
    TEST_ASSERT_EQUAL_HEX8(0, got[1]);
    uint32_t random = seed;
    for (size_t i = 0; i < count; i++) {
      TEST_ASSERT_EQUAL_HEX8((uint8_t)random, got[i + 2]);
      random = gw::ssRandNext(random);
    }
    for (size_t i = 1; i + 1 < packets.size(); i++) {
      if (maxTx < BULK_MPS) TEST_ASSERT_EQUAL_size_t(maxTx, packets[i].size());
      else TEST_ASSERT_EQUAL_size_t(0, packets[i].size() % BULK_MPS);
    }
    TEST_ASSERT_EQUAL_size_t(count % (maxTx < BULK_MPS ? maxTx : BULK_MPS), packets.back().size());
  }
}

void test_read_flux_ack_is_its_own_usb_packet() {
  Rig r;
  r.configure();
  NoDisk d;
  Clock c;
  Bytes tb(25000), sec(22 * 512), fin(8192), pll(8192);
  gw::Device dev(r.serial, d, c,
                 {tb.data(), tb.size(), sec.data(), sec.size(), fin.data(), fin.size(), pll.data(), pll.size()});
  r.hw.events.push_back({FakeHw::E::BulkOut, {7, 8, 0, 0, 0, 0, 3, 0}});
  r.serial.poll();
  dev.process();
  auto packets = r.collect();
  TEST_ASSERT_EQUAL_size_t(2, packets.size());
  const uint8_t ack[] = {7, 0};
  TEST_ASSERT_EQUAL_size_t(2, packets[0].size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ack, packets[0].data(), 2);
  TEST_ASSERT_EQUAL_size_t(1, packets[1].size());
  TEST_ASSERT_EQUAL_HEX8(0, packets[1][0]);  // no-disk stream terminator
}

void test_greaseweazle_protocol_over_usb() {
  Rig r;
  r.configure();
  NoDisk d;
  Clock c;
  Bytes tb(25000), sec(22 * 512), fin(8192), pll(8192);
  gw::Device dev(r.serial, d, c,
                 gw::Buffers{tb.data(), tb.size(), sec.data(), sec.size(), fin.data(), fin.size(),
                             pll.data(), pll.size()});
  r.serial.setClearCommsHandler([](void *p, bool) { ((gw::Device *)p)->requestCommsReset(); }, &dev);
  r.dev = &dev;

  auto exchange = [&](const Bytes &cmd) {
    r.hw.events.push_back({FakeHw::E::BulkOut, cmd});
    Bytes got;
    for (int i = 0; i < 50; i++) {
      r.serial.poll();
      dev.process();
      for (auto &x : r.collect()) got.insert(got.end(), x.begin(), x.end());
    }
    return got;
  };
  Bytes info = exchange({0, 3, 0});  // GetInfo(0)
  TEST_ASSERT_EQUAL_size_t(34, info.size());
  TEST_ASSERT_EQUAL_UINT8(0, info[0]);
  TEST_ASSERT_EQUAL_UINT8(0, info[1]);
  TEST_ASSERT_EQUAL_UINT8(1, info[2]);  // firmware major
  TEST_ASSERT_EQUAL_UINT8(8, info[3]);

  // gw's open sequence: clear comms, then a command.
  r.setBaud(10000);
  r.setBaud(9600);
  Bytes reset = exchange({16, 2});  // Reset
  TEST_ASSERT_EQUAL_size_t(2, reset.size());
  TEST_ASSERT_EQUAL_UINT8(16, reset[0]);
}

void test_clear_endpoint_halt_is_answered() {
  Rig r;
  r.configure();
  r.control(0x02, 1, 0, 0x83, 0);  // CLEAR_FEATURE(ENDPOINT_HALT) on bulk IN: no STALL
  r.control(0x02, 1, 0, 0x02, 0);  // and bulk OUT
  TEST_ASSERT_EQUAL_size_t(2, r.hw.unhalted.size());
  TEST_ASSERT_EQUAL_HEX8(0x83, r.hw.unhalted[0]);
  TEST_ASSERT_EQUAL_HEX8(0x02, r.hw.unhalted[1]);
  bool stalled;
  r.control(0x02, 1, 0, 0x85, 0, {}, &stalled);  // no such endpoint
  TEST_ASSERT_TRUE(stalled);
  Bytes st = r.control(0x82, 0, 0, 0x83, 2);  // GET_STATUS(endpoint): not halted
  TEST_ASSERT_EQUAL_size_t(2, st.size());
  TEST_ASSERT_EQUAL_UINT8(0, st[0]);
  st = r.control(0x81, 0, 0, 0, 2);  // GET_STATUS(interface)
  TEST_ASSERT_EQUAL_size_t(2, st.size());
}

void test_dtr_follows_control_line_state() {
  Rig r;
  r.configure();
  TEST_ASSERT_FALSE(r.core.dtr());
  r.control(0x21, 0x22, 3, 0, 0);  // DTR + RTS
  TEST_ASSERT_TRUE(r.core.dtr());
  TEST_ASSERT_EQUAL_INT(0, r.clears);  // no effect on the protocol
  r.control(0x21, 0x22, 2, 0, 0);  // RTS only
  TEST_ASSERT_FALSE(r.core.dtr());
  r.control(0x21, 0x22, 1, 0, 0);
  r.hw.events.push_back({FakeHw::E::Reset, {}});
  r.pollAll();
  TEST_ASSERT_FALSE(r.core.dtr());  // a bus reset forgets it
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_device_descriptor);
  RUN_TEST(test_configuration_descriptor);
  RUN_TEST(test_string_descriptors);
  RUN_TEST(test_exact_64_byte_reply_ends_with_zlp);
  RUN_TEST(test_unsupported_requests_stall);
  RUN_TEST(test_address_and_configuration);
  RUN_TEST(test_line_coding_and_clear_comms);
  RUN_TEST(test_clear_endpoint_halt_is_answered);
  RUN_TEST(test_dtr_follows_control_line_state);
  RUN_TEST(test_clear_comms_stops_poll_before_later_input);
  RUN_TEST(test_read_across_packets);
  RUN_TEST(test_write_packetising_and_zlp);
  RUN_TEST(test_write_backpressure);
  RUN_TEST(test_flush_boundary_survives_a_busy_endpoint);
  RUN_TEST(test_source_ack_is_its_own_usb_packet);
  RUN_TEST(test_read_flux_ack_is_its_own_usb_packet);
  RUN_TEST(test_clear_drops_everything_and_frees_a_stuck_transfer);
  RUN_TEST(test_greaseweazle_protocol_over_usb);
  return UNITY_END();
}
