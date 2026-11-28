// Host unit tests for lib/Rc522: CRC_A, the init sequence, version decoding, and reading 4- and
// 7-byte UIDs from a fake chip that models the MFRC522's register file and FIFO, and a tag's
// ISO/IEC 14443-3 states (IDLE, READY, ACTIVE, HALT) behind it.
// Run:  pio test -e native
#include <unity.h>

#include <string.h>

#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "Rc522.h"

using namespace rc522;

void setUp() {}
void tearDown() {}

namespace {

struct FakeClock : Clock {
  uint32_t now = 1000;
  uint32_t ms() override { return now; }
  void delayMs(uint32_t ms) override { now += ms ? ms : 1; }
};

struct FakeReset : ResetPin {
  std::vector<bool> levels;
  void set(bool high) override { levels.push_back(high); }
};

// A tag in the field.
struct Card {
  std::vector<uint8_t> uid;  // 4 or 7 bytes
  uint8_t sak = 0x08;        // the final SAK
  uint16_t atqa = 0x0004;
  enum State { Idle, Ready, Active, Halt } state = Idle;
  int level = 0;             // cascade level being selected
  bool badBcc = false;

  // The UID bytes (plus the cascade tag) for cascade level `lv`.
  std::vector<uint8_t> clBytes(int lv) const {
    std::vector<uint8_t> b;
    if (uid.size() == 4) b.assign(uid.begin(), uid.end());
    else if (lv == 0) b = {0x88, uid[0], uid[1], uid[2]};
    else b.assign(uid.begin() + 3, uid.end());
    return b;
  }
  int levels() const { return uid.size() == 4 ? 1 : 2; }
};

struct FakeChip : SpiBus {
  uint8_t regs[64] = {};
  std::deque<uint8_t> fifo;
  std::vector<std::pair<uint8_t, uint8_t>> writes;  // every register write, in order
  uint8_t versionValue = 0x92;
  std::vector<Card> cards;   // in the field; two answering at once collide
  bool wedged = false;       // never raises an interrupt
  int frames = 0;

  void transfer(const uint8_t *tx, uint8_t *rx, size_t n) override {
    TEST_ASSERT_EQUAL_UINT32(2, n);
    TEST_ASSERT_EQUAL_UINT8(0, tx[0] & 0x01);
    const uint8_t reg = (tx[0] >> 1) & 0x3F;
    rx[0] = 0;
    if (tx[0] & 0x80) {
      rx[1] = readReg(reg);
    } else {
      writes.push_back({reg, tx[1]});
      writeReg(reg, tx[1]);
    }
  }

  uint8_t readReg(uint8_t reg) {
    switch (reg) {
      case VersionReg: return versionValue;
      case FIFOLevelReg: return (uint8_t)fifo.size();
      case FIFODataReg: {
        if (fifo.empty()) return 0;
        uint8_t v = fifo.front();
        fifo.pop_front();
        return v;
      }
      default: return regs[reg];
    }
  }

  void writeReg(uint8_t reg, uint8_t v) {
    switch (reg) {
      case ComIrqReg:  // Set1 = 0: clear the bits written as 1
        if (v & 0x80) regs[reg] |= (v & 0x7F);
        else regs[reg] &= (uint8_t)~v;
        return;
      case FIFOLevelReg:
        if (v & 0x80) fifo.clear();
        return;
      case FIFODataReg: fifo.push_back(v); return;
      case CommandReg:
        regs[reg] = v & 0x0F;
        if ((v & 0x0F) == CmdSoftReset) memset(regs, 0, sizeof regs);
        return;
      case BitFramingReg:
        regs[reg] = v & 0x7F;
        if ((v & 0x80) && regs[CommandReg] == CmdTransceive) run(v & 0x07);
        return;
      default: regs[reg] = v; return;
    }
  }

  void answer(std::vector<uint8_t> r, bool collision = false) {
    fifo.assign(r.begin(), r.end());
    regs[ComIrqReg] |= 0x20 | 0x10;  // RxIRq, IdleIRq... (the fake ends the command)
    regs[ErrorReg] = collision ? 0x08 : 0x00;
    if (collision) regs[ComIrqReg] |= 0x02;
    regs[ControlReg] = 0;
  }
  void silence() {
    fifo.clear();
    regs[ComIrqReg] |= 0x01;  // TimerIRq
    regs[ErrorReg] = 0;
  }

  // One frame from the reader: the FIFO's bytes, the last with `bits` valid bits.
  void run(uint8_t bits) {
    frames++;
    std::vector<uint8_t> f(fifo.begin(), fifo.end());
    fifo.clear();
    if (wedged) return;
    std::vector<Card *> who;
    for (Card &c : cards) {
      if (f.size() == 1 && bits == 7) {
        const bool wake = f[0] == 0x52;
        if (f[0] == 0x26 || wake) {
          if (c.state == Card::Idle || (wake && c.state == Card::Halt)) {
            c.state = Card::Ready;
            c.level = 0;
            who.push_back(&c);
          }
        }
        continue;
      }
      if (f.size() == 2 && (f[0] == 0x93 || f[0] == 0x95 || f[0] == 0x97) && f[1] == 0x20) {
        if (c.state == Card::Ready && f[0] == 0x93 + 2 * c.level) who.push_back(&c);
        continue;
      }
      if (f.size() == 9 && f[1] == 0x70) {
        const uint16_t crc = crcA(f.data(), 7);
        if (c.state != Card::Ready || f[0] != 0x93 + 2 * c.level || (f[7] | (f[8] << 8)) != crc) continue;
        std::vector<uint8_t> b = c.clBytes(c.level);
        if (memcmp(f.data() + 2, b.data(), 4)) {
          c.state = Card::Idle;
          continue;
        }
        who.push_back(&c);
        continue;
      }
      if (f.size() == 4 && f[0] == 0x50 && f[1] == 0x00) {
        if (c.state == Card::Active && crcA(f.data(), 2) == (f[2] | (f[3] << 8))) c.state = Card::Halt;
        continue;
      }
      if (c.state != Card::Halt) c.state = Card::Idle;  // anything unexpected
    }
    if (who.empty()) return silence();
    Card &c = *who[0];
    if (f.size() == 1) {
      std::vector<uint8_t> a = {(uint8_t)c.atqa, (uint8_t)(c.atqa >> 8)};
      return answer(a, who.size() > 1 && who[0]->atqa != who[1]->atqa);
    }
    if (f[1] == 0x20) {
      if (who.size() > 1) return answer({0x88, 0x00}, true);  // a garbled, colliding answer
      std::vector<uint8_t> b = c.clBytes(c.level);
      b.push_back((uint8_t)(b[0] ^ b[1] ^ b[2] ^ b[3] ^ (c.badBcc ? 0xFF : 0)));
      return answer(b);
    }
    // SELECT
    const bool more = c.level + 1 < c.levels();
    uint8_t sak[3] = {(uint8_t)(more ? 0x04 : c.sak)};
    appendCrcA(sak, 1);
    if (more) c.level++;
    else c.state = Card::Active;
    answer({sak[0], sak[1], sak[2]});
  }
};

struct Rig {
  FakeChip chip;
  FakeReset rst;
  FakeClock clk;
  Reader rd{chip, &rst, clk};
};

}  // namespace

void test_crc_a_iso_examples() {
  // ISO/IEC 14443-3 Annex B: 00 00 -> A0 1E; 12 34 -> 26 CF. HLTA 50 00 -> 57 CD.
  const uint8_t a[] = {0x00, 0x00}, b[] = {0x12, 0x34}, h[] = {0x50, 0x00};
  TEST_ASSERT_EQUAL_HEX16(0x1EA0, crcA(a, 2));
  TEST_ASSERT_EQUAL_HEX16(0xCF26, crcA(b, 2));
  TEST_ASSERT_EQUAL_HEX16(0xCD57, crcA(h, 2));
  uint8_t f[4] = {0x50, 0x00};
  appendCrcA(f, 2);
  TEST_ASSERT_EQUAL_HEX8(0x57, f[2]);
  TEST_ASSERT_EQUAL_HEX8(0xCD, f[3]);
}

void test_init_sequence() {
  Rig r;
  TEST_ASSERT_EQUAL_HEX8(0x92, r.rd.init(gainReg(48)));
  TEST_ASSERT_EQUAL_UINT32(2, r.rst.levels.size());  // hard reset: low, then high
  TEST_ASSERT_FALSE(r.rst.levels[0]);
  TEST_ASSERT_TRUE(r.rst.levels[1]);
  const std::vector<std::pair<uint8_t, uint8_t>> want = {
      {TxModeReg, 0x00}, {RxModeReg, 0x00}, {TModeReg, 0x80}, {TPrescalerReg, 0xA9}, {TReloadRegH, 0x03},
      {TReloadRegL, 0xE8}, {TxASKReg, 0x40}, {ModeReg, 0x3D}, {CollReg, 0x00}, {RFCfgReg, 0x70}, {TxControlReg, 0x03}};
  TEST_ASSERT_EQUAL_UINT32(want.size(), r.chip.writes.size());
  for (size_t i = 0; i < want.size(); i++) {
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(want[i].first, r.chip.writes[i].first, "register");
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(want[i].second, r.chip.writes[i].second, "value");
  }
  TEST_ASSERT_TRUE(r.rd.configured());
  r.chip.regs[TxControlReg] = 0;  // reset behind our back
  TEST_ASSERT_FALSE(r.rd.configured());
}

void test_init_without_reader() {
  Rig r;
  r.chip.versionValue = 0xFF;
  TEST_ASSERT_FALSE(versionOk(r.rd.init()));
  TEST_ASSERT_TRUE(r.chip.writes.empty());  // nothing configured on a chip that isn't there
  r.chip.versionValue = 0x00;
  TEST_ASSERT_FALSE(versionOk(r.rd.version()));
}

void test_version_and_gain_and_kinds() {
  TEST_ASSERT_EQUAL_STRING("MFRC522 v1.0", chipName(0x91));
  TEST_ASSERT_EQUAL_STRING("MFRC522 v2.0", chipName(0x92));
  TEST_ASSERT_EQUAL_STRING("FM17522 (clone)", chipName(0x88));
  TEST_ASSERT_EQUAL_STRING("FM17522 (clone)", chipName(0xB2));
  TEST_ASSERT_EQUAL_STRING("MFRC522 (clone)", chipName(0x12));
  TEST_ASSERT_EQUAL_STRING("unknown", chipName(0x42));
  TEST_ASSERT_TRUE(versionOk(0x42));
  TEST_ASSERT_FALSE(versionOk(0x00));
  TEST_ASSERT_FALSE(versionOk(0xFF));
  TEST_ASSERT_EQUAL_HEX8(0x00, gainReg(18));
  TEST_ASSERT_EQUAL_HEX8(0x10, gainReg(23));
  TEST_ASSERT_EQUAL_HEX8(0x40, gainReg(33));
  TEST_ASSERT_EQUAL_HEX8(0x50, gainReg(38));
  TEST_ASSERT_EQUAL_HEX8(0x60, gainReg(43));
  TEST_ASSERT_EQUAL_HEX8(0x70, gainReg(48));
  TEST_ASSERT_EQUAL_HEX8(0x10, gainReg(30));  // rounds down
  TEST_ASSERT_EQUAL_STRING("MIFARE Classic 1K", tagKind(0x08, 4));
  TEST_ASSERT_EQUAL_STRING("NTAG / MIFARE Ultralight", tagKind(0x00, 7));
  TEST_ASSERT_EQUAL_STRING("MIFARE Classic 4K", tagKind(0x18, 4));
}

void test_read_4_byte_uid() {
  Rig r;
  r.rd.init();
  Card c;
  c.uid = {0xE9, 0x92, 0xB0, 0x29};
  c.sak = 0x08;
  r.chip.cards.push_back(c);
  ReadResult res = r.rd.readUid();
  TEST_ASSERT_EQUAL_INT((int)Status::Ok, (int)res.status);
  TEST_ASSERT_EQUAL_UINT8(4, res.uid.len);
  TEST_ASSERT_EQUAL_STRING("E992B029", res.uid.hex().c_str());
  TEST_ASSERT_EQUAL_HEX8(0x08, res.uid.sak);
  TEST_ASSERT_EQUAL_HEX16(0x0004, res.uid.atqa);
  TEST_ASSERT_EQUAL_INT(Card::Halt, r.chip.cards[0].state);  // HLTA sent with a good CRC
  // Halted, it still answers the next poll (WUPA wakes it).
  res = r.rd.readUid();
  TEST_ASSERT_EQUAL_INT((int)Status::Ok, (int)res.status);
  TEST_ASSERT_EQUAL_STRING("E992B029", res.uid.hex().c_str());
  // REQA alone doesn't wake a halted tag.
  uint16_t atqa;
  TEST_ASSERT_EQUAL_INT((int)Status::NoCard, (int)r.rd.requestA(&atqa));
}

void test_read_7_byte_uid() {
  Rig r;
  r.rd.init();
  Card c;
  c.uid = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0x80};
  c.sak = 0x00;
  c.atqa = 0x0044;
  r.chip.cards.push_back(c);
  const ReadResult res = r.rd.readUid();
  TEST_ASSERT_EQUAL_INT((int)Status::Ok, (int)res.status);
  TEST_ASSERT_EQUAL_UINT8(7, res.uid.len);
  TEST_ASSERT_EQUAL_STRING("04A1B2C3D4E580", res.uid.hex().c_str());  // cascade tag 0x88 dropped
  TEST_ASSERT_EQUAL_HEX8(0x00, res.uid.sak);
  TEST_ASSERT_EQUAL_STRING("NTAG / MIFARE Ultralight", tagKind(res.uid.sak, res.uid.len));
}

void test_no_card_is_not_an_error() {
  Rig r;
  r.rd.init();
  const uint32_t t0 = r.clk.now;
  const ReadResult res = r.rd.readUid();
  TEST_ASSERT_EQUAL_INT((int)Status::NoCard, (int)res.status);
  TEST_ASSERT_EQUAL_INT((int)Fault::None, (int)res.fault);
  TEST_ASSERT_EQUAL_UINT8(0, res.uid.len);
  TEST_ASSERT_TRUE(r.clk.now - t0 < 10);  // the chip's timer ends it, not the safety stop
}

void test_wedged_chip_times_out() {
  Rig r;
  r.rd.init();
  r.chip.wedged = true;
  const uint32_t t0 = r.clk.now;
  const ReadResult res = r.rd.readUid();
  TEST_ASSERT_EQUAL_INT((int)Status::Error, (int)res.status);
  TEST_ASSERT_EQUAL_INT((int)Fault::Timeout, (int)res.fault);
  TEST_ASSERT_TRUE(r.clk.now - t0 >= 40);
}

void test_collision_is_reported() {
  Rig r;
  r.rd.init();
  Card a, b;
  a.uid = {0xE9, 0x92, 0xB0, 0x29};
  b.uid = {0x77, 0xCF, 0x85, 0x8E};
  r.chip.cards = {a, b};
  const ReadResult res = r.rd.readUid();
  TEST_ASSERT_EQUAL_INT((int)Status::Collision, (int)res.status);
  TEST_ASSERT_EQUAL_UINT8(0, res.uid.len);
}

void test_bad_bcc_is_an_error() {
  Rig r;
  r.rd.init();
  Card c;
  c.uid = {0xE9, 0x92, 0xB0, 0x29};
  c.badBcc = true;
  r.chip.cards.push_back(c);
  const ReadResult res = r.rd.readUid();
  TEST_ASSERT_EQUAL_INT((int)Status::Error, (int)res.status);
  TEST_ASSERT_EQUAL_INT((int)Fault::Bcc, (int)res.fault);
}

void test_uid_compare() {
  Uid a, b;
  a.len = b.len = 4;
  memcpy(a.bytes, "\x01\x02\x03\x04", 4);
  memcpy(b.bytes, "\x01\x02\x03\x04", 4);
  b.sak = 0x08;  // only the UID counts
  TEST_ASSERT_TRUE(a == b);
  b.bytes[3] = 5;
  TEST_ASSERT_TRUE(a != b);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_crc_a_iso_examples);
  RUN_TEST(test_init_sequence);
  RUN_TEST(test_init_without_reader);
  RUN_TEST(test_version_and_gain_and_kinds);
  RUN_TEST(test_read_4_byte_uid);
  RUN_TEST(test_read_7_byte_uid);
  RUN_TEST(test_no_card_is_not_an_error);
  RUN_TEST(test_wedged_chip_times_out);
  RUN_TEST(test_collision_is_reported);
  RUN_TEST(test_bad_bcc_is_an_error);
  RUN_TEST(test_uid_compare);
  return UNITY_END();
}
