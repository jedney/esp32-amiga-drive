// Rc522.cpp - see Rc522.h.
#include "Rc522.h"

#include <stdio.h>
#include <string.h>

namespace rc522 {

namespace {

// ComIrqReg bits
constexpr uint8_t IRQ_TIMER = 0x01, IRQ_IDLE = 0x10, IRQ_RX = 0x20;
// ErrorReg bits
constexpr uint8_t ERR_PROTOCOL = 0x01, ERR_PARITY = 0x02, ERR_COLL = 0x08, ERR_OVERFLOW = 0x10;

constexpr uint8_t REQA = 0x26, WUPA = 0x52, HLTA = 0x50, CASCADE_TAG = 0x88;
constexpr uint8_t SEL[3] = {0x93, 0x95, 0x97};

}  // namespace

uint16_t crcA(const uint8_t *d, size_t n) {
  uint16_t crc = 0x6363;
  for (size_t i = 0; i < n; i++) {
    uint8_t ch = (uint8_t)(d[i] ^ (uint8_t)crc);
    ch = (uint8_t)(ch ^ (uint8_t)(ch << 4));
    crc = (uint16_t)((crc >> 8) ^ ((uint16_t)ch << 8) ^ ((uint16_t)ch << 3) ^ (ch >> 4));
  }
  return crc;
}

void appendCrcA(uint8_t *d, size_t n) {
  const uint16_t c = crcA(d, n);
  d[n] = (uint8_t)c;
  d[n + 1] = (uint8_t)(c >> 8);
}

bool versionOk(uint8_t v) { return v != 0x00 && v != 0xFF; }

const char *chipName(uint8_t v) {
  switch (v) {
    case 0x91: return "MFRC522 v1.0";
    case 0x92: return "MFRC522 v2.0";
    case 0x88: return "FM17522 (clone)";
    case 0x89: return "FM17522E (clone)";
    case 0xB2: return "FM17522 (clone)";
    case 0x12: return "MFRC522 (clone)";
    case 0x00:
    case 0xFF: return "none";
    default: return "unknown";
  }
}

uint8_t gainReg(int dB) {
  // RxGain (bits 6..4): 0 18 dB, 1 23 dB, 4 33 dB, 5 38 dB, 6 43 dB, 7 48 dB (2 and 3 repeat 0 and 1).
  int code = dB >= 48 ? 7 : dB >= 43 ? 6 : dB >= 38 ? 5 : dB >= 33 ? 4 : dB >= 23 ? 1 : 0;
  return (uint8_t)(code << 4);
}

const char *tagKind(uint8_t sak, uint8_t uidLen) {
  switch (sak & 0x7F) {
    case 0x00: return uidLen == 7 ? "NTAG / MIFARE Ultralight" : "ISO 14443-3 tag";
    case 0x08: return "MIFARE Classic 1K";
    case 0x09: return "MIFARE Mini";
    case 0x18: return "MIFARE Classic 4K";
    case 0x10:
    case 0x11: return "MIFARE Plus";
    case 0x20: return "ISO 14443-4 (DESFire, a bank card or a phone)";
    case 0x28: return "MIFARE Classic 1K (emulated)";
    case 0x38: return "MIFARE Classic 4K (emulated)";
    case 0x40: return "NFC peer-to-peer";
    default: return "unknown tag";
  }
}

bool Uid::operator==(const Uid &o) const { return len == o.len && !memcmp(bytes, o.bytes, len); }

std::string Uid::hex() const {
  std::string s;
  char h[3];
  for (uint8_t i = 0; i < len && i < sizeof bytes; i++) {
    snprintf(h, sizeof h, "%02X", bytes[i]);
    s += h;
  }
  return s;
}

const char *faultName(Fault f) {
  switch (f) {
    case Fault::None: return "none";
    case Fault::Timeout: return "the reader didn't finish";
    case Fault::Protocol: return "protocol error";
    case Fault::Length: return "wrong answer length";
    case Fault::Bcc: return "UID check byte wrong";
    case Fault::Crc: return "CRC wrong";
    case Fault::Cascade: return "bad cascade";
  }
  return "?";
}

// ------------------------------------------------------------------ registers
// Address byte: bit 7 = read, bits 6..1 = the register, bit 0 = 0 (datasheet §8.1.2.3).
void Reader::write(uint8_t reg, uint8_t v) {
  const uint8_t tx[2] = {(uint8_t)((reg << 1) & 0x7E), v};
  uint8_t rx[2];
  spi_.transfer(tx, rx, 2);
}

uint8_t Reader::read(uint8_t reg) {
  const uint8_t tx[2] = {(uint8_t)(0x80 | ((reg << 1) & 0x7E)), 0};
  uint8_t rx[2] = {0, 0};
  spi_.transfer(tx, rx, 2);
  return rx[1];
}

uint8_t Reader::version() { return read(VersionReg); }

void Reader::setGain(uint8_t rfCfg) {
  rfCfg_ = (uint8_t)(rfCfg & 0x70);
  write(RFCfgReg, rfCfg_);
}

void Reader::antenna(bool on) {
  const uint8_t v = read(TxControlReg);
  if (on && (v & 0x03) != 0x03) write(TxControlReg, (uint8_t)(v | 0x03));
  if (!on && (v & 0x03)) write(TxControlReg, (uint8_t)(v & ~0x03));
}

bool Reader::configured() {
  return (read(TxControlReg) & 0x03) == 0x03 && read(TModeReg) == 0x80 && read(TPrescalerReg) == 0xA9;
}

void Reader::powerDown() {
  if (reset_) reset_->set(false);
}

uint8_t Reader::init(uint8_t rfCfg) {
  if (reset_) {
    reset_->set(false);
    clock_.delayMs(2);
    reset_->set(true);
    clock_.delayMs(50);  // the oscillator starts (datasheet §8.8.2: 37.74 us plus the crystal)
  } else {
    write(CommandReg, CmdSoftReset);
    const uint32_t t0 = clock_.ms();
    do clock_.delayMs(5);
    while ((read(CommandReg) & 0x10) && clock_.ms() - t0 < 150);  // PowerDown clears when ready
  }
  const uint8_t v = version();
  if (!versionOk(v)) return v;
  write(TxModeReg, 0x00);       // 106 kBd, no CRC: the frames carry their own (software CRC_A)
  write(RxModeReg, 0x00);
  write(TModeReg, 0x80);        // TAuto: the timer starts at the end of each transmission
  write(TPrescalerReg, 0xA9);   // 13.56 MHz / (2 * 169 + 1) = 40 kHz: 25 us per tick
  write(TReloadRegH, 0x03);     // 1000 ticks = 25 ms timeout
  write(TReloadRegL, 0xE8);
  write(TxASKReg, 0x40);        // 100 % ASK modulation
  write(ModeReg, 0x3D);         // CRC preset 0x6363 (ISO 14443-3)
  write(CollReg, 0x00);         // ValuesAfterColl = 0: bits after a collision are cleared
  setGain(rfCfg);
  antenna(true);
  return v;
}

// ------------------------------------------------------------------ frames
Status Reader::transceive(const uint8_t *data, size_t n, uint8_t lastBits, uint8_t *resp, size_t respMax,
                          size_t *respLen, uint8_t *respLastBits, Fault *fault, uint32_t waitMs) {
  Fault dummy;
  Fault &f = fault ? *fault : dummy;
  f = Fault::None;
  *respLen = 0;
  if (respLastBits) *respLastBits = 0;
  write(CommandReg, CmdIdle);      // stop whatever runs
  write(ComIrqReg, 0x7F);          // clear every interrupt flag (Set1 = 0)
  write(FIFOLevelReg, 0x80);       // flush the FIFO
  for (size_t i = 0; i < n; i++) write(FIFODataReg, data[i]);
  write(BitFramingReg, (uint8_t)(lastBits & 0x07));
  write(CommandReg, CmdTransceive);
  write(BitFramingReg, (uint8_t)(0x80 | (lastBits & 0x07)));  // StartSend
  const uint32_t t0 = clock_.ms();
  uint8_t irq;
  for (;;) {
    irq = read(ComIrqReg);
    if (irq & (IRQ_RX | IRQ_IDLE)) break;  // received, or the command ended
    if (irq & IRQ_TIMER) break;            // no answer within 25 ms
    if (clock_.ms() - t0 > waitMs) {
      f = Fault::Timeout;
      write(CommandReg, CmdIdle);
      return Status::Error;
    }
    clock_.delayMs(1);
  }
  write(BitFramingReg, 0x00);
  if (!(irq & IRQ_RX)) return Status::NoCard;  // the timer ran out (or the command ended) with nothing received
  const uint8_t err = read(ErrorReg);
  if (err & (ERR_PROTOCOL | ERR_PARITY | ERR_OVERFLOW)) {
    f = Fault::Protocol;
    return Status::Error;
  }
  size_t got = read(FIFOLevelReg) & 0x7F;
  if (respLastBits) *respLastBits = (uint8_t)(read(ControlReg) & 0x07);
  if (got > respMax) got = respMax;
  for (size_t i = 0; i < got; i++) resp[i] = read(FIFODataReg);
  *respLen = got;
  if (err & ERR_COLL) return Status::Collision;
  return Status::Ok;
}

Status Reader::shortFrame(uint8_t cmd, uint16_t *atqa, Fault *fault) {
  uint8_t r[4];
  size_t n;
  uint8_t bits;
  Fault f;
  const Status s = transceive(&cmd, 1, 7, r, sizeof r, &n, &bits, &f);
  if (fault) *fault = f;
  // Several tags answering at once collide in the ATQA too; the anticollision loop reports it.
  if (s != Status::Ok && s != Status::Collision) return s;
  if (n != 2 || bits != 0) {
    if (fault) *fault = Fault::Length;
    return Status::Error;
  }
  if (atqa) *atqa = (uint16_t)(r[0] | (r[1] << 8));
  return Status::Ok;
}

Status Reader::requestA(uint16_t *atqa, Fault *fault) { return shortFrame(REQA, atqa, fault); }
Status Reader::wakeupA(uint16_t *atqa, Fault *fault) { return shortFrame(WUPA, atqa, fault); }

ReadResult Reader::select() {
  ReadResult out;
  out.status = Status::Error;
  for (int level = 0; level < 3; level++) {
    // Anticollision: SEL, NVB 0x20 (2 bytes sent, no UID bits known) -> 4 UID bytes + BCC.
    const uint8_t ac[2] = {SEL[level], 0x20};
    uint8_t r[5];
    size_t n;
    Status s = transceive(ac, 2, 0, r, sizeof r, &n, nullptr, &out.fault);
    if (s == Status::Collision || s == Status::NoCard) {
      out.status = s;
      return out;
    }
    if (s != Status::Ok) return out;
    if (n != 5) {
      out.fault = Fault::Length;
      return out;
    }
    if ((uint8_t)(r[0] ^ r[1] ^ r[2] ^ r[3]) != r[4]) {
      out.fault = Fault::Bcc;
      return out;
    }
    // SELECT: SEL, NVB 0x70 (all 40 bits), the 5 bytes, CRC_A -> SAK + CRC_A.
    uint8_t sel[9] = {SEL[level], 0x70, r[0], r[1], r[2], r[3], r[4]};
    appendCrcA(sel, 7);
    uint8_t sak[3];
    s = transceive(sel, 9, 0, sak, sizeof sak, &n, nullptr, &out.fault);
    if (s == Status::NoCard || s == Status::Collision) {
      out.status = s;
      return out;
    }
    if (s != Status::Ok) return out;
    if (n != 3) {
      out.fault = Fault::Length;
      return out;
    }
    if (crcA(sak, 1) != (uint16_t)(sak[1] | (sak[2] << 8))) {
      out.fault = Fault::Crc;
      return out;
    }
    out.uid.sak = sak[0];
    if (sak[0] & 0x04) {  // UID not complete: this level's first byte is the cascade tag
      if (r[0] != CASCADE_TAG || level == 2) {
        out.fault = Fault::Cascade;
        return out;
      }
      memcpy(out.uid.bytes + out.uid.len, r + 1, 3);
      out.uid.len = (uint8_t)(out.uid.len + 3);
    } else {
      memcpy(out.uid.bytes + out.uid.len, r, 4);
      out.uid.len = (uint8_t)(out.uid.len + 4);
      out.status = Status::Ok;
      out.fault = Fault::None;
      return out;
    }
  }
  out.fault = Fault::Cascade;
  return out;
}

void Reader::halt() {
  uint8_t h[4] = {HLTA, 0x00};
  appendCrcA(h, 2);
  uint8_t r[4];
  size_t n;
  transceive(h, 4, 0, r, sizeof r, &n);  // a tag that obeys sends nothing back
}

ReadResult Reader::readUid() {
  ReadResult out;
  uint16_t atqa = 0;
  out.status = wakeupA(&atqa, &out.fault);
  if (out.status != Status::Ok) return out;
  out = select();
  out.uid.atqa = atqa;
  if (out.status == Status::Ok) halt();
  else out.uid.len = 0;
  return out;
}

}  // namespace rc522
