// GwUsb.h - USB device core and CDC-ACM serial link for the Greaseweazle-compatible controller.
// Plain C++17, no ESP-IDF dependencies.
//
// A port of the Greaseweazle firmware's own USB stack (Keir Fraser, Unlicense:
// greaseweazle-firmware src/usb/core.c, config.c, cdc_acm.c), following its enumeration,
// descriptors and line-coding handling. The documented 63-byte payload default is an explicit
// packet-pattern deviation for Windows CDC cancellation (docs/usb-packet-loss.md); saved
// full-64 mode remains available. The controller is behind the packet-level Hw interface
// (main/usb_dwc2.* on the ESP32-S3), which mirrors that firmware's usb_driver.
//
// Everything here runs in one task: the hardware is polled (poll()), never driven from an
// interrupt handler or a second task. That is what makes it safe (docs/DESIGN.md, USB).
//
// On top of the packets, Link implements gw::Transport (a byte stream):
//   - IN (to the host): a 4 KB ring, with payloads capped by the controller's txMax (63 by
//     default on the ESP32-S3; saved usb.packet can select 64). In full-MPS mode, flush() ends
//     the transfer with a short packet or ZLP.
//   - OUT (from the host): the controller's packet queue, read byte-wise.
//   - clear() (Greaseweazle's "clear comms") drops queued input, the ring, and any IN transfer
//     still waiting in the controller for a host that has stopped reading.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "GwProtocol.h"

namespace gwusb {

constexpr uint8_t EP0_MPS = 64;
constexpr uint16_t BULK_MPS = 64;  // Full Speed
// Endpoints, as Greaseweazle: 0x81 notification (interrupt IN), 0x02 bulk OUT, 0x83 bulk IN.
constexpr uint8_t EP_NOTIFY = 1, EP_RX = 2, EP_TX = 3;
constexpr uint32_t BAUD_CLEAR_COMMS = 10000;

enum class EpType : uint8_t { Control = 0, Iso = 1, Bulk = 2, Interrupt = 3 };

class Core;

// Packet-level USB device controller (Greaseweazle's struct usb_driver).
struct Hw {
  virtual ~Hw() = default;
  // Handle pending controller events, calling back into core (bus reset, EP0 SETUP/OUT/IN
  // complete). Returns false when there was nothing to do.
  virtual bool process(Core &core) = 0;
  virtual void setAddress(uint8_t addr) = 0;
  virtual void configureEp(uint8_t ep, EpType type, uint16_t mps) = 0;  // ep with 0x80 = IN
  // OUT endpoint: length of the next queued packet, or -1 if none.
  virtual int rxReady(uint8_t ep) = 0;
  // Consume the next OUT packet, copying up to len bytes of it (buf may be null to discard).
  virtual void read(uint8_t ep, void *buf, uint32_t len) = 0;
  // IN endpoint: true when the previous transfer has completed.
  virtual bool txReady(uint8_t ep) = 0;
  // Start one IN transfer of len bytes (0 = a zero-length packet). len <= txMax(ep); it is
  // split into max-packet-size packets, so only the last may be short.
  virtual void write(uint8_t ep, const void *buf, uint32_t len) = 0;
  // May be below the descriptor MPS to make each byte-stream transfer a short packet.
  virtual uint32_t txMax(uint8_t ep) = 0;
  // Reset IN output state, abandoning any transfer the host hasn't collected. Also valid
  // when idle; txReady() is true afterwards.
  virtual void abortTx(uint8_t ep) = 0;
  virtual void stall(uint8_t ep) = 0;
  // CLEAR_FEATURE(ENDPOINT_HALT): clear any STALL on this endpoint (0x80 = IN) and reset its data
  // toggle to DATA0, as the host resets its own.
  virtual void clearHalt(uint8_t ep) = 0;
};

struct Identity {
  uint16_t vid = 0x1209, pid = 0x4D69;  // pid.codes / Greaseweazle
  uint16_t bcdDevice = 0x0100;          // as Greaseweazle: device release 1.0
  const char *manufacturer = "";
  const char *product = "Greaseweazle";
  const char *serial = "";
};

// The device core: control transfers on EP0 and the CDC-ACM class requests.
class Core {
public:
  Core(Hw &hw, const Identity &id) : hw_(hw), id_(id) {}

  // Called by Hw::process().
  void busReset();
  void enumDone();
  void ep0Rx(bool setup);  // Greaseweazle's handle_rx_ep0
  void ep0TxDone();        // handle_tx_ep0

  bool configured() const { return configured_; }
  // Diagnostics: control requests answered with STALL, and the setup bytes of the last one.
  uint32_t stalledRequests() const { return stalls_; }
  const uint8_t *lastStalledRequest() const { return lastStalled_; }
  uint32_t baud() const { return lineCoding_.baud; }
  // DTR as last set by the host (SET_CONTROL_LINE_STATE). Greaseweazle ignores it; here it only
  // tells whether a program has the port open (FloppyBridge and the gw tools raise it).
  bool dtr() const { return lineState_ & 1; }

  // Hooks into the serial link (set by Link).
  struct Listener {
    virtual void usbReset() = 0;       // bus reset: the link restarts
    virtual void usbConfigured() = 0;  // SET_CONFIGURATION
    virtual void clearComms() = 0;     // line coding changed to 10000 baud
  };
  void setListener(Listener *l) { listener_ = l; }

  // Descriptors, exposed for the unit tests.
  static const uint8_t *deviceDescriptor(const Identity &id);  // 18 bytes, in a static buffer
  static const uint8_t *configDescriptor(size_t *len);         // 67 bytes

private:
  struct __attribute__((packed)) Request {
    uint8_t bmRequestType, bRequest;
    uint16_t wValue, wIndex, wLength;
  };
  struct __attribute__((packed)) LineCoding {
    uint32_t baud = 9600;
    uint8_t nrStop = 0, parity = 0, nrData = 8;
  };

  bool handleRequest();
  bool handleClassRequest();
  void writeEp0();
  bool dataOut() const { return !(req_.bmRequestType & 0x80); }

  Hw &hw_;
  Identity id_;
  Listener *listener_ = nullptr;
  bool configured_ = false;
  LineCoding lineCoding_;
  uint16_t lineState_ = 0;
  uint32_t stalls_ = 0;
  uint8_t lastStalled_[8] = {};

  // ep0 state (Greaseweazle's struct ep0)
  Request req_ = {};
  uint8_t data_[128] = {};
  int dataLen_ = -1;
  const uint8_t *txP_ = nullptr;
  int txTodo_ = -1;
  bool txTrunc_ = false;
};

// The CDC data link as a byte stream for gw::Device.
class Link : public gw::Transport, private Core::Listener {
public:
  Link(Hw &hw, Core &core);

  // Poll the controller until it has nothing more to report, then move queued output into an
  // IN transfer. Returns true when a 10000-baud "clear comms" (or a bus reset) was seen: the
  // clear-comms handler has then been called, and the controller is not polled again until the
  // protocol calls clear(), so nothing the host sent afterwards is read before the reset.
  bool poll();
  // Hand pending output to the controller (also done by write/flush/poll).
  void pumpTx();
  // Called once per clear-comms or bus reset (from poll), busReset telling which; the protocol's
  // requestCommsReset() / requestBusReset() go here.
  void setClearCommsHandler(void (*fn)(void *, bool busReset), void *ctx) {
    onClear_ = fn;
    onClearCtx_ = ctx;
  }

  // gw::Transport
  size_t read(uint8_t *buf, size_t max) override;
  size_t write(const uint8_t *buf, size_t n) override;
  void flush() override;
  void clear() override;
  void discardOutput() override;

  bool configured() const { return core_.configured(); }
  size_t txQueued() const { return txCount_; }

private:
  void usbReset() override;
  void usbConfigured() override;
  void clearComms() override;
  void resetState();

  Hw &hw_;
  Core &core_;
  void (*onClear_)(void *, bool) = nullptr;
  void *onClearCtx_ = nullptr;
  bool clearSeen_ = false;
  bool busResetSeen_ = false;
  bool holdForReset_ = false;

  // OUT: the current packet, consumed byte-wise.
  uint8_t rxPkt_[BULK_MPS] = {};
  uint16_t rxLen_ = 0, rxPos_ = 0;

  // IN: ring buffer
  static constexpr size_t TX_RING = 4096;
  uint8_t ring_[TX_RING] = {};
  size_t txHead_ = 0, txCount_ = 0;
  uint32_t stage_[512 / 4] = {};  // contiguous copy for one transfer (word-aligned)
  bool flushPending_ = false;
  bool zlpOwed_ = false;  // last transfer ended on a full packet with no short packet since
};

}  // namespace gwusb
