// Rc522.h - a register-level driver for the NXP MFRC522 (RC522 modules) that reads the UIDs of
// ISO/IEC 14443-A tags: MIFARE Classic cards and fobs (4-byte UIDs), NTAG/Ultralight stickers
// (7 bytes), 10-byte UIDs. Nothing is ever written to a tag. Written from the MFRC522 datasheet
// and ISO/IEC 14443-3 (the Arduino MFRC522 library, Unlicense, was read for behaviour). Plain
// C++17, no ESP-IDF dependencies: the hardware is behind SpiBus, ResetPin and Clock.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>

namespace rc522 {

// One SPI transaction of n bytes, chip select held for its length (the implementation's job).
class SpiBus {
public:
  virtual void transfer(const uint8_t *tx, uint8_t *rx, size_t n) = 0;
  virtual ~SpiBus() = default;
};

// The RST pin: low = hard power-down.
class ResetPin {
public:
  virtual void set(bool high) = 0;
  virtual ~ResetPin() = default;
};

class Clock {
public:
  virtual uint32_t ms() = 0;
  virtual void delayMs(uint32_t ms) = 0;  // may yield to other tasks
  virtual ~Clock() = default;
};

// Registers (datasheet §9).
enum Reg : uint8_t {
  CommandReg = 0x01, ComIEnReg = 0x02, ComIrqReg = 0x04, DivIrqReg = 0x05, ErrorReg = 0x06,
  Status2Reg = 0x08, FIFODataReg = 0x09, FIFOLevelReg = 0x0A, ControlReg = 0x0C, BitFramingReg = 0x0D,
  CollReg = 0x0E, ModeReg = 0x11, TxModeReg = 0x12, RxModeReg = 0x13, TxControlReg = 0x14,
  TxASKReg = 0x15, RFCfgReg = 0x26, TModeReg = 0x2A, TPrescalerReg = 0x2B, TReloadRegH = 0x2C,
  TReloadRegL = 0x2D, VersionReg = 0x37,
};
enum Cmd : uint8_t { CmdIdle = 0x00, CmdTransceive = 0x0C, CmdSoftReset = 0x0F };

// ISO/IEC 14443-3 Annex B CRC_A (preset 0x6363). Sent low byte first.
uint16_t crcA(const uint8_t *data, size_t n);
// Appends the CRC_A of data[0..n) at data[n], data[n+1].
void appendCrcA(uint8_t *data, size_t n);

// VersionReg: 0x91/0x92 genuine MFRC522 v1.0/v2.0; 0x88, 0x89, 0xB2, 0x12 common clones.
// 0x00 and 0xFF mean nothing answered on SPI (wiring, power, or the chip held in reset).
bool versionOk(uint8_t v);
const char *chipName(uint8_t v);  // "MFRC522 v2.0", "FM17522 (clone)", ..., "unknown"

// The receiver gain in RFCfgReg for a gain in dB: 18, 23, 33, 38, 43 or 48 (others round down
// to the nearest; below 18 gives 18).
uint8_t gainReg(int dB);

// What a tag is, from its SAK (and UID length): "MIFARE Classic 1K", "NTAG / MIFARE Ultralight", ...
const char *tagKind(uint8_t sak, uint8_t uidLen);

struct Uid {
  uint8_t bytes[10] = {};
  uint8_t len = 0;     // 4, 7 or 10
  uint8_t sak = 0;
  uint16_t atqa = 0;   // as received: first byte in the low 8 bits
  bool operator==(const Uid &o) const;
  bool operator!=(const Uid &o) const { return !(*this == o); }
  std::string hex() const;  // upper case, no separators: "E992B029"
};

enum class Status : uint8_t {
  Ok,
  NoCard,     // no tag answered (the chip's 25 ms timer ran out)
  Collision,  // more than one tag answered at once
  Error,      // see Fault
};

enum class Fault : uint8_t {
  None,
  Timeout,   // the chip never finished the command (no reader, or it was reset)
  Protocol,  // parity, protocol or FIFO overflow error flagged by the chip
  Length,    // an answer of the wrong length
  Bcc,       // the UID's check byte is wrong
  Crc,       // the SAK's CRC_A is wrong
  Cascade,   // a cascade level without the cascade tag 0x88, or a fourth level
};
const char *faultName(Fault f);

struct ReadResult {
  Status status = Status::NoCard;
  Fault fault = Fault::None;
  Uid uid;
};

class Reader {
public:
  // reset may be nullptr (soft reset only).
  Reader(SpiBus &spi, ResetPin *reset, Clock &clock) : spi_(spi), reset_(reset), clock_(clock) {}

  // Hard reset (RST) or soft reset, then the timer (25 ms timeout), 100 % ASK, CRC preset
  // 0x6363, the receiver gain and the antenna on. Returns the VersionReg value it read; check it
  // with versionOk().
  uint8_t init(uint8_t rfCfg = 0x70);
  uint8_t version();
  void setGain(uint8_t rfCfg);
  void antenna(bool on);
  // True while the chip still has the settings init() made (antenna on, timer set): false after
  // it was reset behind our back (a power glitch), so the caller can init() again.
  bool configured();
  // Holds the chip in hard power-down (RST low), if the reset pin is wired.
  void powerDown();

  // Sends `n` bytes, the last one with `lastBits` valid bits (0 = all 8), and receives the answer
  // into resp (at most respMax bytes): *respLen bytes, the last with *respLastBits valid (0 = 8).
  // waitMs bounds the whole command; the chip's own timer (25 ms) normally ends it first.
  Status transceive(const uint8_t *data, size_t n, uint8_t lastBits, uint8_t *resp, size_t respMax,
                    size_t *respLen, uint8_t *respLastBits = nullptr, Fault *fault = nullptr,
                    uint32_t waitMs = 40);

  Status requestA(uint16_t *atqa, Fault *fault = nullptr);  // REQA: tags in IDLE
  Status wakeupA(uint16_t *atqa, Fault *fault = nullptr);   // WUPA: tags in IDLE or HALT
  // Anticollision and SELECT through cascade levels 1-3 for the tag that answered REQA/WUPA.
  // Collisions are reported, not resolved: one printed floppy carries one tag.
  ReadResult select();
  void halt();  // HLTA: the tag stays quiet until the next WUPA
  // WUPA, select, HLTA: Ok with the UID and SAK, NoCard, Collision or Error. WUPA (not REQA), so a
  // tag that stays on the reader answers every poll.
  ReadResult readUid();

  void write(uint8_t reg, uint8_t v);
  uint8_t read(uint8_t reg);

private:
  Status shortFrame(uint8_t cmd, uint16_t *atqa, Fault *fault);

  SpiBus &spi_;
  ResetPin *reset_;
  Clock &clock_;
  uint8_t rfCfg_ = 0x70;
};

}  // namespace rc522
