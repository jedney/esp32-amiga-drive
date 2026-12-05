// GwProtocol.cpp - see GwProtocol.h and docs/greaseweazle-protocol.md §3.
#include "GwProtocol.h"

#include <string.h>

#include "AmigaMfm.h"

namespace gw {

namespace {

constexpr int MAX_CYL = 255;          // logical limit (GW has none; int16 seeks beyond are refused)
constexpr int END_STOP_CYL = 83;      // the head can't physically go further
constexpr int IMAGE_CYLS = amfm::CYLINDERS;  // tracks at or beyond this read as unformatted
constexpr uint32_t DEFAULT_LINGER = SAMPLE_FREQ / 2000;  // 500 us, the firmware default

inline uint32_t le32(const uint8_t *p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
inline void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

inline uint32_t cellTicks(bool hd) { return SAMPLE_FREQ / (hd ? 1000000 : 500000); }

}  // namespace

Device::Device(Transport &t, Drive &d, Platform &p, const Buffers &b, EventSink *ev,
               const Identity &id)
    : t_(t), d_(d), p_(p), buf_(b), ev_(ev), id_(id) {
  lastCmdUs_ = p_.micros();
}

void Device::emit(Ev type, int32_t a, int32_t b, int32_t c, uint32_t d, uint32_t e) {
  if (!ev_) return;
  Event x;
  x.type = type; x.a = a; x.b = b; x.c = c; x.d = d; x.e = e;
  ev_->event(x);
}

bool Device::busy() const { return st_ != St::CmdWait || txLen_ > txPos_ || cmdLen_ > 0; }

Device::Status Device::status() const {
  Status s;
  s.bus = bus_;
  s.unit = unit_;
  s.motor = unit_ >= 0 && motor_[motorIndex(unit_)];
  s.cyl = cyl_;
  s.head = head_;
  s.initialised = initialised_;
  s.streaming = st_ != St::CmdWait;
  s.lastFluxStatus = fluxStatus_;
  s.reading = st_ == St::ReadStream && !readEmpty_;
  s.writing = st_ == St::WriteRx;
  s.streamBytes = readBytes_;
  s.txPending = (uint32_t)(txLen_ - txPos_);
  s.idleMs = (uint32_t)(p_.micros() - lastCmdUs_) / 1000u;
  return s;
}

// ------------------------------------------------------------------------------ output queue

void Device::out(const void *p, size_t n) {
  if (n > outFree()) n = outFree();  // callers size their writes; never overrun
  memcpy(tx_ + txLen_, p, n);
  txLen_ += n;
}

bool Device::pumpOut() {
  while (txPos_ < txLen_) {
    size_t n = t_.write(tx_ + txPos_, txLen_ - txPos_);
    if (n == 0) {
      if (!outBlocked_) {
        outBlocked_ = true;
        outBlockedUs_ = p_.micros();
      }
      return false;
    }
    outBlocked_ = false;
    txPos_ += n;
  }
  outBlocked_ = false;
  if (txLen_) {
    // Greaseweazle's floppy_end_command() sends a standalone ACK before streaming. Within
    // the stream body, flush only its end, never each time this staging buffer drains.
    if (flushBeforeStream_ || (st_ != St::ReadStream && st_ != St::SourceBytes)) t_.flush();
    flushBeforeStream_ = false;
    txLen_ = txPos_ = 0;
  }
  return true;
}

void Device::reply(uint8_t ack, const void *payload, size_t n) {
  uint8_t h[2] = {cmd_[0], ack};
  out(h, 2);
  if (payload && n) out(payload, n);
}

// ---------------------------------------------------------------------------------- process

void Device::process() {
  if (busResetPending_) {
    busResetPending_ = false;
    commsResetPending_ = false;
    doCommsReset(true);
  }
  if (commsResetPending_) {
    commsResetPending_ = false;
    doCommsReset(false);
  }
  for (int guard = 0; guard < 256; guard++) {
    if (!pumpOut()) {  // wait for TX space
      if (outBlocked_ && (uint32_t)(p_.micros() - outBlockedUs_) >= STALL_US) {
        abandon(0);
        continue;
      }
      return;
    }
    switch (st_) {
      case St::CmdWait: {
        if (cmdLen_ == 0 && watchdogArmed_ &&
            (uint32_t)(p_.micros() - lastCmdUs_) >= (uint32_t)delays_.watchdog * 1000u) {
          watchdogArmed_ = false;
          emit(Ev::Watchdog);
          quiesce();
        }
        // [cmd, len, args...]: read the header, then the rest of the command.
        if (cmdLen_ < 2) {
          cmdLen_ += t_.read(cmd_ + cmdLen_, 2 - cmdLen_);
          if (cmdLen_ < 2) return;
        }
        size_t len = cmd_[1];
        if (len < 2 || len > sizeof cmd_) len = 2;  // nonsense length: execute() refuses it
        if (cmdLen_ < len) {
          cmdLen_ += t_.read(cmd_ + cmdLen_, len - cmdLen_);
          if (cmdLen_ < len) return;
        }
        execute();
        cmdLen_ = 0;
        lastCmdUs_ = p_.micros();
        watchdogArmed_ = true;
        break;
      }
      case St::ReadStream:
        if (outFree() < 64) return;
        pumpRead();
        break;
      case St::WriteRx: {
        uint8_t scratch[256];
        bool room = fluxInLen_ < buf_.fluxInBytes;
        uint8_t *dst = room ? buf_.fluxIn + fluxInLen_ : scratch;
        size_t max = room ? buf_.fluxInBytes - fluxInLen_ : sizeof scratch;
        size_t n = t_.read(dst, max);
        if (n == 0) {
          if (!inputStalled()) return;
          abandon(1);
          break;
        }
        inputUs_ = p_.micros();
        const uint8_t *z = (const uint8_t *)memchr(dst, 0, n);
        if (room) fluxInLen_ += z ? (size_t)(z - dst) + 1 : n;
        else fluxInOverflow_ = true;
        if (z) finishWrite();
        break;
      }
      case St::SourceBytes: {
        size_t n = outFree();
        if (n == 0) return;
        if (n > ssTodo_) n = ssTodo_;
        for (size_t i = 0; i < n; i++) {
          tx_[txLen_++] = (uint8_t)ssRand_;
          ssRand_ = ssRandNext(ssRand_);
        }
        ssTodo_ -= n;
        if (ssTodo_ == 0) {
          ssUs_ = (p_.micros() - ssStartUs_) | 1;
          st_ = St::CmdWait;
          lastCmdUs_ = p_.micros();
        }
        break;
      }
      case St::SinkBytes: {
        uint8_t b[256];
        size_t n = t_.read(b, ssTodo_ < sizeof b ? ssTodo_ : sizeof b);
        if (n == 0) {
          if (!inputStalled()) return;
          abandon(2);
          break;
        }
        inputUs_ = p_.micros();
        for (size_t i = 0; i < n; i++) {
          if (b[i] != (uint8_t)ssRand_) ssStatus_ = ACK_BAD_COMMAND;
          ssRand_ = ssRandNext(ssRand_);
        }
        ssTodo_ -= n;
        if (ssTodo_ == 0) {
          ssUs_ = (p_.micros() - ssStartUs_) | 1;
          out(&ssStatus_, 1);
          st_ = St::CmdWait;
          lastCmdUs_ = p_.micros();
        }
        break;
      }
    }
  }
}

void Device::doCommsReset(bool busReset) {
  // As the firmware's floppy_configure(): abort any flux operation, empty the buffers, go back
  // to waiting for a command. Drives (motor, select, head) are left as they are, except after a
  // bus reset, where floppy_reset() also quiesces them.
  st_ = St::CmdWait;
  cmdLen_ = 0;
  txLen_ = txPos_ = 0;
  flushBeforeStream_ = false;
  outBlocked_ = false;
  t_.clear();
  watchdogArmed_ = true;
  lastCmdUs_ = p_.micros();
  emit(Ev::CommsReset, busReset ? 1 : 0);
  if (busReset) quiesce();
}

void Device::abandon(int what) {
  // The host has gone (STALL_US): drop what it never took, forget a half-received write (nothing
  // is written to the disk), and wait for the next command.
  emit(Ev::Abandoned, what);
  st_ = St::CmdWait;
  cmdLen_ = 0;
  txLen_ = txPos_ = 0;
  flushBeforeStream_ = false;
  outBlocked_ = false;
  fluxInLen_ = 0;
  t_.discardOutput();
  watchdogArmed_ = true;
  lastCmdUs_ = p_.micros();
}

// --------------------------------------------------------------------------- drive mechanics

int Device::motorIndex(int unit) const { return bus_ == BUS_SHUGART ? 0 : unit; }

bool Device::spinning() { return unit_ >= 0 && motor_[motorIndex(unit_)] && d_.present(); }

void Device::quiesce() {
  for (int i = 0; i < 4; i++)
    if (motor_[i]) {
      motor_[i] = false;
      emit(Ev::Motor, i, 0);
    }
  if (unit_ >= 0) emit(Ev::Deselect, unit_);
  unit_ = -1;
}

uint8_t Device::select(int unit) {
  if (unit == unit_) return ACK_OKAY;
  if (bus_ == BUS_NONE) return ACK_NO_BUS;
  if (unit < 0 || unit >= (bus_ == BUS_IBMPC ? 2 : 4)) return ACK_BAD_UNIT;
  unit_ = unit;  // every unit is our one drive (protocol doc §6)
  p_.delayUs(delays_.select_delay);
  emit(Ev::Select, unit);
  return ACK_OKAY;
}

uint8_t Device::motor(int unit, bool on) {
  if (bus_ == BUS_NONE) return ACK_NO_BUS;
  if (unit < 0 || unit >= (bus_ == BUS_IBMPC ? 2 : 4)) return ACK_BAD_UNIT;
  int i = motorIndex(unit);  // Shugart units share one motor line
  if (motor_[i] == on) return ACK_OKAY;
  motor_[i] = on;
  emit(Ev::Motor, unit, on);
  if (on) p_.delayUs((uint32_t)delays_.motor_delay * 1000u);
  return ACK_OKAY;
}

void Device::waitSettle() {
  if (!settlePending_) return;
  int32_t left = (int32_t)(settleUntilUs_ - p_.micros());
  if (left > 0) p_.delayUs((uint32_t)left);
  settlePending_ = false;
}

// One step pulse per cylinder, step_delay apart. The latch logic lives in the Drive.
void Device::stepTo(int cyl) {
  while (cyl_ != cyl) {
    int dir = cyl > cyl_ ? 1 : -1;
    cyl_ += dir;
    physCyl_ += dir;
    if (physCyl_ < 0) physCyl_ = 0;
    if (physCyl_ > END_STOP_CYL) physCyl_ = END_STOP_CYL;
    d_.stepPulse();
    p_.delayUs(delays_.step_delay);
  }
}

uint8_t Device::seek(int cyl) {
  if (unit_ < 0) return ACK_NO_UNIT;
  waitSettle();
  if (!initialised_) {
    // Recalibrate: step outwards until TRK0 is seen (as the firmware does after a reset).
    const int steps = physCyl_;
    const uint32_t t0 = p_.micros();
    cyl_ = physCyl_;
    if (steps) emit(Ev::SeekStart, steps, 0, steps, delays_.step_delay);
    stepTo(0);
    initialised_ = true;
    if (steps) emit(Ev::Seek, steps, 0, steps, delays_.step_delay, p_.micros() - t0);
    p_.delayUs((uint32_t)delays_.seek_settle * 1000u);
  }
  if (cyl < 0 || cyl > MAX_CYL) return ACK_BAD_CYLINDER;
  if (cyl == cyl_) return ACK_OKAY;
  const int from = cyl_, steps = cyl > cyl_ ? cyl - cyl_ : cyl_ - cyl;
  const uint32_t t0 = p_.micros();
  emit(Ev::SeekStart, from, cyl, steps, delays_.step_delay);
  stepTo(cyl);
  emit(Ev::Seek, from, cyl, steps, delays_.step_delay, p_.micros() - t0);
  settleUntilUs_ = p_.micros() + (uint32_t)delays_.seek_settle * 1000u;
  settlePending_ = true;
  return ACK_OKAY;
}

uint8_t Device::getPin(int pin, uint8_t *level) {
  // A deselected drive doesn't drive its outputs: the pulled-up lines read high.
  const bool sel = unit_ >= 0;
  switch (pin) {
    case 2: *level = pin2_; return ACK_OKAY;
    case 8: {  // /INDEX: low for ~2 ms once per revolution while spinning
      *level = 1;
      if (sel && spinning() && (p_.micros() % 200000u) < 2000u) *level = 0;
      return ACK_OKAY;
    }
    case 26: *level = (sel && physCyl_ == 0) ? 0 : 1; return ACK_OKAY;
    case 28: *level = (sel && d_.writeProtected()) ? 0 : 1; return ACK_OKAY;
    case 34: *level = (sel && d_.diskChangeLatched()) ? 0 : 1; return ACK_OKAY;
    default: return ACK_BAD_PIN;
  }
}

// ---------------------------------------------------------------------------------- commands

void Device::execute() {
  const uint8_t c = cmd_[0];
  const size_t len = cmdLen_ >= 2 && cmd_[1] >= 2 && cmd_[1] <= sizeof cmd_ ? cmd_[1] : 0;
  const uint8_t *a = cmd_ + 2;
  if (len == 0) return reply(ACK_BAD_COMMAND);

  switch (c) {
    case CMD_GET_INFO: {
      if (len != 3) break;
      uint8_t info[32] = {};
      switch (a[0]) {
        case 0:
          info[0] = id_.fw_major;
          info[1] = id_.fw_minor;
          info[2] = 1;  // main firmware
          info[3] = CMD_MAX;
          put32(info + 4, SAMPLE_FREQ);
          info[8] = id_.hw_model;
          info[9] = id_.hw_submodel;
          info[10] = id_.usb_speed;
          info[11] = id_.mcu_id;
          put16(info + 12, id_.mcu_mhz);
          put16(info + 14, id_.mcu_sram_kb);
          put16(info + 16, id_.usb_buf_kb);
          return reply(ACK_OKAY, info, 32);
        case 1:
          put32(info + 0, ssBytes_);
          put32(info + 4, ssUs_);
          put32(info + 8, ssBytes_);
          put32(info + 12, ssUs_);
          return reply(ACK_OKAY, info, 32);
        case 7: case 8: case 9: {
          int u = a[0] == 7 ? unit_ : a[0] - 8;
          if (bus_ == BUS_NONE) return reply(ACK_NO_BUS);
          if (u < 0) return reply(ACK_NO_UNIT);
          if (u >= (bus_ == BUS_IBMPC ? 2 : 4)) return reply(ACK_BAD_UNIT);
          uint32_t flags = (initialised_ ? 1u : 0u) | (motor_[motorIndex(u)] ? 2u : 0u);
          put32(info, flags);
          put32(info + 4, (uint32_t)cyl_);
          return reply(ACK_OKAY, info, 32);
        }
        default: break;
      }
      break;
    }
    case CMD_SEEK: {
      int cyl;
      if (len == 3) cyl = (int8_t)a[0];
      else if (len == 4) cyl = (int16_t)(a[0] | (a[1] << 8));
      else break;
      return reply(seek(cyl));
    }
    case CMD_HEAD: {
      if (len != 3 || a[0] > 1) break;
      if (head_ != a[0]) {
        head_ = a[0];
        emit(Ev::Head, head_);
      }
      return reply(ACK_OKAY);
    }
    case CMD_SET_PARAMS: {
      if (len < 3 || a[0] != 0 || len > 3 + sizeof(Delays)) break;
      memcpy(&delays_, a + 1, len - 3);
      emit(Ev::Params, delays_.step_delay, delays_.seek_settle, delays_.motor_delay, delays_.watchdog);
      return reply(ACK_OKAY);
    }
    case CMD_GET_PARAMS: {
      if (len != 4 || a[0] != 0 || a[1] > sizeof(Delays)) break;
      return reply(ACK_OKAY, &delays_, a[1]);
    }
    case CMD_MOTOR: {
      if (len != 4 || (a[1] & ~1)) break;
      return reply(motor(a[0], a[1] & 1));
    }
    case CMD_READ_FLUX: {
      if (len < 8 || len > 12) break;
      return startRead(a, len - 2);
    }
    case CMD_WRITE_FLUX: {
      if (len < 4 || len > 8) break;
      waitSettle();
      if (!d_.present() || d_.writeProtected()) {
        fluxStatus_ = ACK_WRPROT;
        return reply(ACK_WRPROT);
      }
      reply(ACK_OKAY);
      fluxInLen_ = 0;
      fluxInOverflow_ = false;
      writeCue_ = a[0] != 0;
      readStartUs_ = inputUs_ = p_.micros();
      st_ = St::WriteRx;
      return;
    }
    case CMD_GET_FLUX_STATUS: {
      if (len != 2) break;
      return reply(fluxStatus_);
    }
    case CMD_SELECT: {
      if (len != 3) break;
      return reply(select(a[0]));
    }
    case CMD_DESELECT: {
      if (len != 2) break;
      if (unit_ >= 0) emit(Ev::Deselect, unit_);
      unit_ = -1;
      return reply(ACK_OKAY);
    }
    case CMD_SET_BUS_TYPE: {
      if (len != 3 || a[0] > BUS_SHUGART) break;
      if (a[0] != bus_) {
        quiesce();
        bus_ = (Bus)a[0];
        for (bool &m : motor_) m = false;
        initialised_ = false;
        emit(Ev::BusType, bus_);
      }
      return reply(ACK_OKAY);
    }
    case CMD_SET_PIN: {
      if (len != 4 || (a[1] & ~1)) break;
      if (a[0] != 2) return reply(ACK_BAD_PIN);
      pin2_ = a[1];
      return reply(ACK_OKAY);
    }
    case CMD_RESET: {
      if (len != 2) break;
      delays_ = Delays();
      quiesce();
      bus_ = BUS_NONE;
      for (bool &m : motor_) m = false;
      initialised_ = false;  // the head stays where it physically is
      pin2_ = 0;
      emit(Ev::Reset);
      return reply(ACK_OKAY);
    }
    case CMD_ERASE_FLUX: {
      if (len != 6) break;
      waitSettle();
      if (!d_.present() || d_.writeProtected()) {
        fluxStatus_ = ACK_WRPROT;
        return reply(ACK_WRPROT);
      }
      reply(ACK_OKAY);
      const uint32_t ticks = le32(a);
      p_.delayUs((uint32_t)((uint64_t)ticks * 1000000u / SAMPLE_FREQ));
      // Only the in-RAM copy is erased; the image is untouched.
      erasedTrack_ = track();
      erasedChange_ = d_.changeCount();
      cacheTrack_ = -1;
      fluxStatus_ = ACK_OKAY;
      emit(Ev::EraseFlux, cyl_, head_, 0, ticks);
      uint8_t st = ACK_OKAY;
      return out(&st, 1);
    }
    case CMD_SOURCE_BYTES:
    case CMD_SINK_BYTES: {
      if (len != 10) break;
      ssTodo_ = le32(a);
      ssRand_ = le32(a + 4);
      ssBytes_ = ssTodo_;
      ssStatus_ = ACK_OKAY;
      ssStartUs_ = p_.micros();
      reply(ACK_OKAY);
      if (ssTodo_ == 0) {
        if (c == CMD_SINK_BYTES) out(&ssStatus_, 1);
        return;
      }
      inputUs_ = p_.micros();
      st_ = c == CMD_SOURCE_BYTES ? St::SourceBytes : St::SinkBytes;
      flushBeforeStream_ = c == CMD_SOURCE_BYTES;
      return;
    }
    case CMD_GET_PIN: {
      if (len != 3) break;
      uint8_t level = 0;
      uint8_t rc = getPin(a[0], &level);
      return rc == ACK_OKAY ? reply(rc, &level, 1) : reply(rc);
    }
    case CMD_NOCLICK_STEP: {
      if (len != 2) break;
      uint8_t rc = seek(0);
      if (rc != ACK_OKAY) return reply(rc);
      // Step outward from cylinder 0: the drive ignores it, but the pulse resets Disk Change.
      const bool was = d_.diskChangeLatched();
      d_.stepPulse();
      p_.delayUs(delays_.step_delay);
      emit(Ev::NoClickStep, was && !d_.diskChangeLatched());
      return reply(ACK_OKAY);
    }
    default:  // Update, GetIndexTimes, SwitchFwMode, TestMode, unknown
      break;
  }
  reply(ACK_BAD_COMMAND);
}

// ----------------------------------------------------------------------------------- reading

bool Device::prepareTrack(int cells) {
  const int tr = track();
  const uint32_t change = d_.changeCount();
  const bool hd = d_.hd();
  const bool erased = erasedTrack_ == tr && erasedChange_ == change;
  if (!erased && cacheTrack_ == tr && cacheChange_ == change && cacheHd_ == hd) return true;

  const size_t bytes = (size_t)cells / 8;
  if (bytes > buf_.trackBitsBytes) return false;
  bool ok = false;
  if (!erased && cyl_ < IMAGE_CYLS) {
    const int nsec = hd ? amfm::HD_SECTORS : amfm::DD_SECTORS;
    ok = (size_t)nsec * 512 <= buf_.sectorsBytes && d_.readTrack(tr, buf_.sectors) &&
         amfm::encodeTrack(buf_.sectors, nsec, tr, buf_.trackBits, (uint32_t)cells);
  }
  if (!ok) memset(buf_.trackBits, 0, bytes);  // unformatted / erased: index pulses only
  cacheTrack_ = erased ? -1 : tr;
  cacheChange_ = change;
  cacheHd_ = hd;
  return true;
}

void Device::startRead(const uint8_t *a, size_t n) {
  gwflux::Streamer::Params p;
  p.ticks = le32(a);
  p.maxIndex = (uint32_t)(a[4] | (a[5] << 8));
  p.linger = DEFAULT_LINGER;
  if (n >= 10) p.linger = le32(a + 6);
  else if (n > 6) {  // partial optional field, as the firmware's memcpy would do
    uint8_t l[4];
    memcpy(l, &p.linger, 4);
    memcpy(l, a + 6, n - 6);
    memcpy(&p.linger, l, 4);
  }

  waitSettle();
  reply(ACK_OKAY);
  fluxStatus_ = ACK_OKAY;
  flushBeforeStream_ = true;
  readStartUs_ = p_.micros();
  readBytes_ = 0;
  readEmpty_ = !spinning();
  if (!readEmpty_) {
    const bool hd = d_.hd();
    const uint32_t cells = amfm::cellsFor(hd);
    prepareTrack((int)cells);
    // The disk turns continuously: start wherever it is now.
    const uint32_t startBit = (uint32_t)(((uint64_t)readStartUs_ * cells / 200000u) % cells);
    // Jitter seed: any non-zero value; varies per read.
    const uint32_t seed = jitter_ ? (uint32_t)readStartUs_ | 1u : 0;
    streamer_.begin(buf_.trackBits, cells, cellTicks(hd), startBit, p, seed);
  } else if (p.maxIndex) {
    // No disk / motor off / no unit: no index pulses. GW waits 2 s before giving up; we answer
    // at once (protocol doc §3.4).
    fluxStatus_ = ACK_NO_INDEX;
    emptyTicksLeft_ = 0;
  } else {
    emptyTicksLeft_ = p.ticks;  // a time-limited read of a silent drive: no flux, status Okay
  }
  st_ = St::ReadStream;
}

void Device::pumpRead() {
  bool done = false;
  if (!readEmpty_) {
    size_t n = streamer_.fill(tx_ + txLen_, outFree());
    txLen_ += n;
    readBytes_ += n;
    done = streamer_.done();
  } else {
    while (emptyTicksLeft_ && outFree() >= 8) {
      uint32_t s = emptyTicksLeft_ > gwflux::N28_MAX ? gwflux::N28_MAX : (uint32_t)emptyTicksLeft_;
      txLen_ += gwflux::putSpace(tx_ + txLen_, s);
      readBytes_ += 6;
      emptyTicksLeft_ -= s;
    }
    if (!emptyTicksLeft_ && outFree() >= 1) {
      tx_[txLen_++] = 0;
      readBytes_++;
      done = true;
    }
  }
  if (done) {
    // Revolutions of disk time covered, in tenths (rounded: the last flux falls just short of
    // the requested time).
    const uint64_t rev = streamer_.revolutionTicks();
    const int32_t revs10 = readEmpty_ || !rev ? 0 : (int32_t)((streamer_.lastFluxTicks() * 10 + rev / 2) / rev);
    emit(Ev::ReadFlux, cyl_, head_, revs10, readBytes_, p_.micros() - readStartUs_);
    st_ = St::CmdWait;
    lastCmdUs_ = p_.micros();
  }
}

// ----------------------------------------------------------------------------------- writing

void Device::finishWrite() {
  uint8_t status = ACK_OKAY;
  uint32_t valid = 0, changed = 0;
  if (!spinning()) {
    status = writeCue_ ? ACK_NO_INDEX : ACK_OKAY;  // nothing turning: nothing written
  } else if (cyl_ < IMAGE_CYLS) {
    const bool hd = d_.hd();
    const int nsec = hd ? amfm::HD_SECTORS : amfm::DD_SECTORS;
    amfm::Pll pll;
    pll.begin((float)cellTicks(hd), buf_.pllBits, (uint32_t)(buf_.pllBitsBytes * 8));
    gwflux::parse(
        buf_.fluxIn, fluxInLen_, [&](uint32_t t) { pll.flux(t); }, [](uint32_t) {});
    valid = amfm::decodeTrack(buf_.pllBits, pll.bits(), nsec, track(), buf_.sectors);
    if (valid && !d_.writeTrack(track(), buf_.sectors, valid, &changed)) status = ACK_OUT_OF_FLASH;
  }
  if (erasedTrack_ == track()) erasedTrack_ = -1;
  cacheTrack_ = -1;  // re-encode from the image on the next read
  fluxStatus_ = status;
  out(&status, 1);
  emit(Ev::WriteFlux, cyl_, head_, status, valid, changed);
  st_ = St::CmdWait;
  lastCmdUs_ = p_.micros();
}

}  // namespace gw
