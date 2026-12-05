// GwProtocol.h - Greaseweazle-compatible floppy controller with one drive, as a host-testable
// state machine. Plain C++17, no ESP-IDF dependencies.
//
// Behaviour follows Greaseweazle firmware v1.8 (Keir Fraser, Unlicense) as recorded in
// docs/greaseweazle-protocol.md §3, with the deliberate deviations listed in §6 of that file.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "GwFlux.h"

namespace gw {

enum Cmd : uint8_t {
  CMD_GET_INFO = 0, CMD_UPDATE = 1, CMD_SEEK = 2, CMD_HEAD = 3, CMD_SET_PARAMS = 4,
  CMD_GET_PARAMS = 5, CMD_MOTOR = 6, CMD_READ_FLUX = 7, CMD_WRITE_FLUX = 8,
  CMD_GET_FLUX_STATUS = 9, CMD_GET_INDEX_TIMES = 10, CMD_SWITCH_FW_MODE = 11, CMD_SELECT = 12,
  CMD_DESELECT = 13, CMD_SET_BUS_TYPE = 14, CMD_SET_PIN = 15, CMD_RESET = 16,
  CMD_ERASE_FLUX = 17, CMD_SOURCE_BYTES = 18, CMD_SINK_BYTES = 19, CMD_GET_PIN = 20,
  CMD_TEST_MODE = 21, CMD_NOCLICK_STEP = 22, CMD_MAX = 22
};

enum Ack : uint8_t {
  ACK_OKAY = 0, ACK_BAD_COMMAND = 1, ACK_NO_INDEX = 2, ACK_NO_TRK0 = 3, ACK_FLUX_OVERFLOW = 4,
  ACK_FLUX_UNDERFLOW = 5, ACK_WRPROT = 6, ACK_NO_UNIT = 7, ACK_NO_BUS = 8, ACK_BAD_UNIT = 9,
  ACK_BAD_PIN = 10, ACK_BAD_CYLINDER = 11, ACK_OUT_OF_SRAM = 12, ACK_OUT_OF_FLASH = 13
};

enum Bus : uint8_t { BUS_NONE = 0, BUS_IBMPC = 1, BUS_SHUGART = 2 };

constexpr uint32_t SAMPLE_FREQ = 24000000;  // deliberate: GW uses 72 MHz (protocol doc §6)
constexpr uint32_t BAUD_CLEAR_COMMS = 10000;

// Delay parameters (CMD_{GET,SET}_PARAMS index 0), little-endian u16s.
struct Delays {
  uint16_t select_delay = 10;    // us after asserting a drive select
  uint16_t step_delay = 10000;   // us after each step pulse
  uint16_t seek_settle = 15;     // ms after a seek
  uint16_t motor_delay = 750;    // ms after turning a motor on
  uint16_t watchdog = 10000;     // ms without a command before motors stop
  uint16_t pre_write = 100;      // us
  uint16_t post_write = 1000;    // us
  uint16_t index_mask = 200;     // us
};
static_assert(sizeof(Delays) == 16, "Delays must match the 16-byte gw_delay struct");

// ------------------------------------------------------------------------------- interfaces

// The USB CDC link. All calls are non-blocking.
struct Transport {
  virtual ~Transport() = default;
  virtual size_t read(uint8_t *buf, size_t max) = 0;          // bytes received so far
  virtual size_t write(const uint8_t *buf, size_t n) = 0;     // bytes accepted (may be < n)
  virtual void flush() = 0;                                   // send a partly filled packet
  virtual void clear() = 0;                                   // drop unread RX and unsent TX
  virtual void discardOutput() = 0;                           // drop unsent TX only
};

// The one floppy drive's media (disk set, image, latch).
struct Drive {
  virtual ~Drive() = default;
  virtual bool present() = 0;
  virtual bool writeProtected() = 0;
  virtual bool hd() = 0;
  virtual bool diskChangeLatched() = 0;
  virtual void stepPulse() = 0;            // clears the latch if a disk is present
  virtual uint32_t changeCount() = 0;      // changes on every eject/insert
  virtual bool readTrack(int track, uint8_t *buf) = 0;  // sectors*512 bytes
  virtual bool writeTrack(int track, const uint8_t *data, uint32_t validMask, uint32_t *changed) = 0;
};

struct Platform {
  virtual ~Platform() = default;
  virtual uint32_t micros() = 0;
  virtual void delayUs(uint32_t us) = 0;   // mechanical delays (may yield)
};

// Drive operations, for the event log and the sound hook.
enum class Ev : uint8_t {
  Select, Deselect, Motor, Seek, Head, ReadFlux, WriteFlux, EraseFlux, NoClickStep, Reset,
  BusType, Watchdog, CommsReset, Params, Abandoned,
  SeekStart  // the head is about to step (for the drive sounds; not in the event log)
};
// Fields per type (mirrors evlog::Type, which the firmware maps these to):
//   Select/Deselect a=unit; Motor a=unit b=on; Seek a=from b=to c=steps d=step delay us
//   e=duration us; Head a=head; ReadFlux a=cyl b=head c=revolutions x10 d=bytes e=duration us;
//   WriteFlux a=cyl b=head c=status d=sectors decoded e=sectors changed (masks);
//   EraseFlux a=cyl b=head d=ticks; NoClickStep a=cleared Disk Change; BusType a=bus;
//   Params a=step delay us b=settle ms c=motor delay ms d=watchdog ms; CommsReset a=1 bus reset;
//   Abandoned a=0 output, 1 WriteFlux data, 2 SinkBytes data (see STALL_US);
//   SeekStart a=from b=to c=steps d=step delay us: sent just before the first step pulse of a
//   seek or recalibration (Seek follows once the steps are done); none for no steps, nor for
//   NoClickStep's ignored outward pulse.
struct Event {
  Ev type;
  int32_t a = 0, b = 0, c = 0;
  uint32_t d = 0, e = 0;
};
struct EventSink {
  virtual ~EventSink() = default;
  virtual void event(const Event &e) = 0;
};

// Firmware identity reported by GetInfo(0). Defaults: protocol doc §3.1 / §6.
struct Identity {
  uint8_t fw_major = 1, fw_minor = 8;
  uint8_t hw_model = 4, hw_submodel = 2;  // Greaseweazle V4.1
  uint8_t usb_speed = 0;                  // Full Speed
  uint8_t mcu_id = 0;
  uint16_t mcu_mhz = 240, mcu_sram_kb = 512, usb_buf_kb = 0;
};

// Working memory (PSRAM on the ESP32).
struct Buffers {
  uint8_t *trackBits;   size_t trackBitsBytes;  // >= 25000 (one HD track of MFM)
  uint8_t *sectors;     size_t sectorsBytes;    // >= 22*512
  uint8_t *fluxIn;      size_t fluxInBytes;     // WriteFlux stream (~64 KB+)
  uint8_t *pllBits;     size_t pllBitsBytes;    // decoded write bitcells (~40 KB DD, 80 KB HD)
};

// -------------------------------------------------------------------------------- the device

class Device {
public:
  Device(Transport &t, Drive &d, Platform &p, const Buffers &b, EventSink *ev = nullptr,
         const Identity &id = Identity());

  // Runs until there is nothing more to do right now (waiting for input or for TX space).
  void process();
  // SET_LINE_CODING to 10000 baud. Safe to call from another task: handled in process().
  void requestCommsReset() { commsResetPending_ = true; }
  // USB bus reset: as Greaseweazle's floppy_reset(), a comms reset that also stops the motors and
  // deselects. Handled in process().
  void requestBusReset() { busResetPending_ = true; }
  // True while a command is in progress or output is still queued.
  bool busy() const;

  // For the console.
  struct Status {
    Bus bus; int unit; bool motor; int cyl; int head; bool initialised; bool streaming;
    uint8_t lastFluxStatus;
    bool reading;  // streaming a ReadFlux from a turning disk (not an empty/no-disk read)
    bool writing;  // receiving a WriteFlux stream
    uint32_t streamBytes;  // bytes of the current/last flux stream produced so far
    uint32_t txPending;    // bytes queued in the protocol's own output buffer
    uint32_t idleMs;       // since the last command
  };
  Status status() const;
  const Delays &delays() const { return delays_; }

  // Console "opt jitter": ReadFlux moves each transition by a pseudo-random -1/0/+1 tick
  // (±42 ns at 24 MHz), so the host's PLL sees an imperfect drive. Takes effect at the next read.
  void setJitter(bool on) { jitter_ = on; }
  bool jitter() const { return jitter_; }

  // A host that stops taking output (a reply or stream), or stops sending the data of a WriteFlux
  // or SinkBytes, for this long has gone: FloppyBridge itself gives up after 2.2 s. The output
  // is dropped (or the write abandoned) and the drive waits for a command again, so the next
  // session starts clean even without a "clear comms" (FloppyBridge never sends one). A real
  // Greaseweazle waits forever (protocol doc section 6).
  static constexpr uint32_t STALL_US = 3000000;

private:
  enum class St : uint8_t { CmdWait, ReadStream, WriteRx, SourceBytes, SinkBytes };

  // command handling
  void execute();
  void reply(uint8_t ack, const void *payload = nullptr, size_t n = 0);
  void quiesce();
  void doCommsReset(bool busReset);
  void abandon(int what);
  bool inputStalled() { return (uint32_t)(p_.micros() - inputUs_) >= STALL_US; }
  uint8_t select(int unit);
  uint8_t motor(int unit, bool on);
  uint8_t seek(int cyl);
  void stepTo(int cyl);
  void waitSettle();
  int motorIndex(int unit) const;
  bool spinning();
  int track() const { return cyl_ * 2 + head_; }
  uint8_t getPin(int pin, uint8_t *level);

  // flux paths
  void startRead(const uint8_t *args, size_t n);
  void pumpRead();
  void finishWrite();
  bool prepareTrack(int cells);

  // output queue
  void out(const void *p, size_t n);
  bool pumpOut();
  size_t outFree() const { return sizeof(tx_) - txLen_; }

  void emit(Ev t, int32_t a = 0, int32_t b = 0, int32_t c = 0, uint32_t d = 0, uint32_t e = 0);

  Transport &t_;
  Drive &d_;
  Platform &p_;
  Buffers buf_;
  EventSink *ev_;
  Identity id_;
  Delays delays_;

  // protocol state
  St st_ = St::CmdWait;
  uint8_t cmd_[64];
  size_t cmdLen_ = 0;
  // Retained diagnostic layout from the packet-loss investigation: 1500 avoided sharing the
  // host's 4096-byte read alignment. Buffer sizing was not the fix; Windows cancellation
  // discarded received bytes (docs/usb-packet-loss.md). Keep this independent of USB MPS.
  uint8_t tx_[1500];
  size_t txLen_ = 0, txPos_ = 0;
  bool flushBeforeStream_ = false;  // Greaseweazle sends the ACK as its own USB transfer
  volatile bool commsResetPending_ = false;
  volatile bool busResetPending_ = false;
  bool outBlocked_ = false;    // pumpOut could write nothing at its last attempt...
  uint32_t outBlockedUs_ = 0;  // ...since this time
  uint32_t inputUs_ = 0;       // last data received in WriteRx / SinkBytes
  volatile bool jitter_ = false;
  bool watchdogArmed_ = false;
  uint32_t lastCmdUs_ = 0;
  uint8_t fluxStatus_ = ACK_OKAY;

  // controller/drive state
  Bus bus_ = BUS_NONE;
  int unit_ = -1;
  bool motor_[4] = {};
  int cyl_ = 0;               // logical cylinder (GW's unit.cyl)
  int physCyl_ = 0;           // where the head really is (kept across Reset)
  bool initialised_ = false;  // head position known since the last Reset/SetBusType
  int head_ = 0;
  uint8_t pin2_ = 0;          // density select (SetPin 2)
  uint32_t settleUntilUs_ = 0;
  bool settlePending_ = false;

  // track cache
  int cacheTrack_ = -1;
  uint32_t cacheChange_ = 0;
  bool cacheHd_ = false;
  int erasedTrack_ = -1;
  uint32_t erasedChange_ = 0;

  // read stream
  gwflux::Streamer streamer_;
  uint32_t readStartUs_ = 0, readBytes_ = 0;
  bool readEmpty_ = false;
  uint64_t emptyTicksLeft_ = 0;

  // write stream
  size_t fluxInLen_ = 0;
  bool fluxInOverflow_ = false, writeCue_ = false;

  // source/sink
  uint32_t ssTodo_ = 0, ssRand_ = 0, ssStartUs_ = 0, ssBytes_ = 0, ssUs_ = 1;
  uint8_t ssStatus_ = ACK_OKAY;
};

// Greaseweazle's source/sink pseudo-random sequence.
inline uint32_t ssRandNext(uint32_t x) { return (x & 1) ? (x >> 1) ^ 0x80000062u : x >> 1; }

}  // namespace gw
