// GwUsb.cpp - see GwUsb.h.
//
// The control-transfer handling (Core::ep0Rx, handleRequest, writeEp0), the descriptors and the
// CDC-ACM class requests follow the Greaseweazle firmware's src/usb/core.c, config.c and
// cdc_acm.c (Keir Fraser, released into the public domain under the Unlicense), translated to
// C++ with the same structure and names where practical.
#include "GwUsb.h"

#include <string.h>

namespace gwusb {

namespace {

// bRequest: standard request codes
constexpr uint8_t GET_STATUS = 0, CLEAR_FEATURE = 1, SET_ADDRESS = 5, GET_DESCRIPTOR = 6,
                  SET_CONFIGURATION = 9;
constexpr uint16_t FEATURE_ENDPOINT_HALT = 0;
// descriptor types
constexpr uint8_t DESC_DEVICE = 1, DESC_CONFIGURATION = 2, DESC_STRING = 3,
                  DESC_DEVICE_QUALIFIER = 6, DESC_CS_INTERFACE = 0x24;
// CDC class requests
constexpr uint8_t CDC_SET_LINE_CODING = 0x20, CDC_GET_LINE_CODING = 0x21,
                  CDC_SET_CONTROL_LINE_STATE = 0x22, CDC_SEND_BREAK = 0x23;
constexpr int NR_STRING_DESC = 4;

// Greaseweazle's Full Speed configuration descriptor (config.c), byte for byte except the
// notification endpoint's wMaxPacketSize/bInterval, which are as there too: 64 bytes, 255 ms.
const uint8_t CONFIG_FS[] = {
    0x09, DESC_CONFIGURATION, 0x43, 0x00, 0x02, 0x01, 0x00, 0x80, 0xFA,
    // CDC Communication interface: CDC ACM, AT command protocol
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, 0x00,
    // Header functional descriptor (CDC 1.10)
    0x05, DESC_CS_INTERFACE, 0x00, 0x10, 0x01,
    // ACM functional descriptor: supports line coding and serial state
    0x04, DESC_CS_INTERFACE, 0x02, 0x02,
    // Union functional descriptor: control 0, data 1
    0x05, DESC_CS_INTERFACE, 0x06, 0x00, 0x01,
    // Call management functional descriptor
    0x05, DESC_CS_INTERFACE, 0x01, 0x03, 0x01,
    // Notification endpoint 0x81, interrupt, 64 bytes, 255 ms
    0x07, 0x05, 0x80 | EP_NOTIFY, 0x03, 0x40, 0x00, 0xFF,
    // CDC Data interface
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,
    // Data OUT endpoint 0x02, bulk, 64 bytes
    0x07, 0x05, EP_RX, 0x02, 0x40, 0x00, 0x00,
    // Data IN endpoint 0x83, bulk, 64 bytes
    0x07, 0x05, 0x80 | EP_TX, 0x02, 0x40, 0x00, 0x00};
static_assert(sizeof(CONFIG_FS) == 0x43, "wTotalLength");

template <class T> T minOf(T a, T b) { return a < b ? a : b; }

}  // namespace

// ------------------------------------------------------------------------------------ Core

const uint8_t *Core::deviceDescriptor(const Identity &id) {
  static uint8_t d[18];
  const uint8_t v[18] = {18, DESC_DEVICE,
                         0x00, 0x02,  // USB 2.0
                         2, 0, 0,     // class, subclass, protocol: CDC
                         EP0_MPS,
                         (uint8_t)id.vid, (uint8_t)(id.vid >> 8),
                         (uint8_t)id.pid, (uint8_t)(id.pid >> 8),
                         (uint8_t)id.bcdDevice, (uint8_t)(id.bcdDevice >> 8),
                         1, 2, 3,     // manufacturer, product, serial
                         1};          // configurations
  memcpy(d, v, sizeof d);
  return d;
}

const uint8_t *Core::configDescriptor(size_t *len) {
  *len = sizeof CONFIG_FS;
  return CONFIG_FS;
}

void Core::busReset() {
  configured_ = false;
  lineState_ = 0;
  dataLen_ = -1;  // clear any control transfer in progress
  txTodo_ = -1;
  if (listener_) listener_->usbReset();
}

void Core::enumDone() { hw_.configureEp(0, EpType::Control, EP0_MPS); }

bool Core::handleRequest() {
  const Request &r = req_;
  bool handled = true;

  if (dataOut() && r.wLength > sizeof data_) {
    handled = false;  // control OUT too long
  } else if ((r.bmRequestType == 0x80 || r.bmRequestType == 0x81 || r.bmRequestType == 0x82) &&
             r.bRequest == GET_STATUS) {
    // Device, interface or endpoint: all zero (bus powered, no remote wakeup, not halted: no
    // endpoint is ever halted by this device). Greaseweazle answers the device form only.
    dataLen_ = 2;
    memset(data_, 0, 2);
  } else if (r.bmRequestType == 0x02 && r.bRequest == CLEAR_FEATURE &&
             r.wValue == FEATURE_ENDPOINT_HALT) {
    // A host "resets the pipe" this way after an error. Greaseweazle STALLs it; answering keeps
    // the data toggles of host and device in step.
    const uint8_t ep = (uint8_t)r.wIndex;
    if (ep == 0 || ep == 0x80 || (ep == (0x80 | EP_NOTIFY)) || ep == EP_RX || ep == (0x80 | EP_TX))
      hw_.clearHalt(ep);
    else
      handled = false;
  } else if (r.bmRequestType == 0x80 && r.bRequest == GET_DESCRIPTOR) {
    const uint8_t type = r.wValue >> 8, idx = (uint8_t)r.wValue;
    if (type == DESC_DEVICE && idx == 0) {
      dataLen_ = 18;
      memcpy(data_, deviceDescriptor(id_), 18);
    } else if (type == DESC_DEVICE_QUALIFIER && idx == 0) {
      handled = false;  // Full Speed only
    } else if (type == DESC_CONFIGURATION && idx == 0) {
      dataLen_ = sizeof CONFIG_FS;
      memcpy(data_, CONFIG_FS, sizeof CONFIG_FS);
    } else if (type == DESC_STRING && idx < NR_STRING_DESC) {
      int i = 2;
      if (idx == 0) {
        data_[i++] = 0x09;  // LANGID: US English
        data_[i++] = 0x04;
      } else {
        const char *s = idx == 1 ? id_.manufacturer : idx == 2 ? id_.product : id_.serial;
        for (; *s && i + 2 <= (int)sizeof data_; s++) {
          data_[i++] = (uint8_t)*s;
          data_[i++] = 0;
        }
      }
      data_[0] = (uint8_t)i;
      data_[1] = DESC_STRING;
      dataLen_ = i;
    } else {
      handled = false;
    }
  } else if (r.bmRequestType == 0x00 && r.bRequest == SET_ADDRESS) {
    hw_.setAddress(r.wValue & 0x7f);
  } else if (r.bmRequestType == 0x00 && r.bRequest == SET_CONFIGURATION) {
    // cdc_acm_set_configuration()
    hw_.configureEp(0x80 | EP_NOTIFY, EpType::Interrupt, 64);
    hw_.configureEp(EP_RX, EpType::Bulk, BULK_MPS);
    hw_.configureEp(0x80 | EP_TX, EpType::Bulk, BULK_MPS);
    configured_ = true;
    if (listener_) listener_->usbConfigured();
  } else if ((r.bmRequestType & 0x7f) == 0x21) {
    handled = handleClassRequest();
  } else {
    handled = false;
  }

  if (!dataOut() && dataLen_ > (int)r.wLength) dataLen_ = r.wLength;
  return handled;
}

bool Core::handleClassRequest() {
  switch (req_.bRequest) {
    case CDC_SET_LINE_CODING: {
      LineCoding lc;
      memcpy(&lc, data_, sizeof lc);
      // A change to 10000 baud is Greaseweazle's "clear comms" signal.
      if (lineCoding_.baud != lc.baud && lc.baud == BAUD_CLEAR_COMMS && listener_)
        listener_->clearComms();
      lineCoding_ = lc;
      return true;
    }
    case CDC_GET_LINE_CODING:
      memcpy(data_, &lineCoding_, sizeof lineCoding_);
      dataLen_ = sizeof lineCoding_;
      return true;
    case CDC_SET_CONTROL_LINE_STATE:  // DTR/RTS: no effect on the protocol, as Greaseweazle
      lineState_ = req_.wValue;
      return true;
    case CDC_SEND_BREAK:
      return true;
    default:
      return false;
  }
}

void Core::writeEp0() {
  if (txTodo_ < 0 || !hw_.txReady(0)) return;
  const int len = minOf<int>(txTodo_, EP0_MPS);
  hw_.write(0, txP_, (uint32_t)len);
  txP_ += len;
  txTodo_ -= len;
  // USB 1.1 §5.5.3: the data stage ends with the exact amount requested or a short/zero packet.
  if (txTodo_ == 0 && (!txTrunc_ || len < EP0_MPS)) txTodo_ = -1;
}

void Core::ep0Rx(bool setup) {
  bool ready = false;

  if (setup) {
    // Setup stage
    dataLen_ = 0;
    txTodo_ = -1;
    hw_.read(0, &req_, sizeof req_);
    ready = !dataOut() || req_.wLength == 0;
  } else if (dataLen_ < 0) {
    // Unexpected transaction
    hw_.stall(0);
    hw_.read(0, nullptr, 0);
  } else if (dataOut()) {
    // OUT control transfer: data from the host
    const int len = hw_.rxReady(0);
    if (len < 0) return;
    int l = 0;
    if (dataLen_ < (int)sizeof data_) l = minOf<int>((int)sizeof data_ - dataLen_, len);
    hw_.read(0, data_ + dataLen_, (uint32_t)l);
    dataLen_ += len;
    if (dataLen_ >= req_.wLength) {
      dataLen_ = req_.wLength;
      ready = true;
    }
  } else {
    // IN control transfer: status from the host
    hw_.read(0, nullptr, 0);
    txTodo_ = -1;
    dataLen_ = -1;  // complete
  }

  if (!ready) return;

  if (!handleRequest()) {
    hw_.stall(0);  // unhandled: STALL
    dataLen_ = -1;
    stalls_++;
    memcpy(lastStalled_, &req_, sizeof lastStalled_);
  } else if (!dataOut()) {
    // IN: send the data
    txP_ = data_;
    txTodo_ = dataLen_;
    txTrunc_ = dataLen_ < (int)req_.wLength;
    writeEp0();
  } else {
    // OUT: send the status
    txP_ = nullptr;
    txTodo_ = 0;
    txTrunc_ = false;
    writeEp0();
    dataLen_ = -1;
  }
}

void Core::ep0TxDone() { writeEp0(); }

// ------------------------------------------------------------------------------------ Link

Link::Link(Hw &hw, Core &core) : hw_(hw), core_(core) { core_.setListener(this); }

void Link::resetState() {
  rxLen_ = rxPos_ = 0;
  txHead_ = txCount_ = 0;
  flushPending_ = zlpOwed_ = false;
}

void Link::usbReset() {
  resetState();
  clearSeen_ = busResetSeen_ = true;  // the protocol restarts too
}

void Link::usbConfigured() { resetState(); }

void Link::clearComms() { clearSeen_ = true; }

bool Link::poll() {
  // After a clear-comms (or bus reset) the protocol must reset before anything the host sent
  // later is read, so the controller is left alone until clear() is called. Its receive FIFO
  // keeps everything in order meanwhile (and NAKs the host when full).
  if (!holdForReset_) {
    clearSeen_ = busResetSeen_ = false;
    for (int guard = 0; guard < 256 && !clearSeen_; guard++)
      if (!hw_.process(core_)) break;
    if (clearSeen_ && onClear_) {
      holdForReset_ = true;
      onClear_(onClearCtx_, busResetSeen_);  // may call clear() at once
      pumpTx();
      return true;
    }
  }
  pumpTx();
  return false;
}

size_t Link::read(uint8_t *buf, size_t max) {
  if (!core_.configured()) return 0;
  size_t n = 0;
  while (n < max) {
    if (rxPos_ == rxLen_) {
      const int len = hw_.rxReady(EP_RX);
      if (len < 0) break;
      rxLen_ = (uint16_t)minOf<int>(len, BULK_MPS);
      rxPos_ = 0;
      hw_.read(EP_RX, rxPkt_, rxLen_);
      continue;  // (a zero-length packet just ends here)
    }
    const size_t k = minOf<size_t>(max - n, (size_t)(rxLen_ - rxPos_));
    memcpy(buf + n, rxPkt_ + rxPos_, k);
    rxPos_ += (uint16_t)k;
    n += k;
  }
  return n;
}

size_t Link::write(const uint8_t *buf, size_t n) {
  if (!core_.configured()) return 0;
  // A flush is a packet boundary even when its short packet must wait for the endpoint.
  // Let the producer retry once that packet has been staged; never merge a stream's ACK
  // with data generated while the ACK is still waiting in this ring.
  if (flushPending_) {
    pumpTx();
    if (flushPending_) return 0;
  }
  n = minOf(n, TX_RING - txCount_);
  for (size_t i = 0; i < n;) {
    const size_t at = (txHead_ + txCount_) % TX_RING;
    const size_t k = minOf(n - i, TX_RING - at);
    memcpy(ring_ + at, buf + i, k);
    txCount_ += k;
    i += k;
  }
  pumpTx();
  return n;
}

void Link::flush() {
  flushPending_ = true;
  pumpTx();
}

void Link::pumpTx() {
  if (!core_.configured() || !hw_.txReady(EP_TX)) return;
  const size_t limit = minOf<size_t>(hw_.txMax(EP_TX), sizeof stage_);
  if (!limit) return;
  // A limit below the descriptor MPS deliberately completes each USB transfer with one short
  // packet. CDC remains the same byte stream; no padding or mid-stream ZLP is inserted.
  const size_t quantum = minOf<size_t>(limit, BULK_MPS);
  size_t n;
  if (txCount_ >= quantum) {
    n = minOf<size_t>(txCount_, limit);
    n -= n % quantum;
    zlpOwed_ = n % BULK_MPS == 0;
  } else if (flushPending_) {
    flushPending_ = false;
    if (txCount_ == 0) {
      // The data ended on a packet boundary: a zero-length packet tells the host it's complete
      // (Greaseweazle does the same).
      if (zlpOwed_) hw_.write(EP_TX, nullptr, 0);
      zlpOwed_ = false;
      return;
    }
    n = txCount_;
    zlpOwed_ = false;
  } else {
    return;  // a partial packet waits for more data or a flush
  }
  uint8_t *stage = (uint8_t *)stage_;
  for (size_t i = 0; i < n;) {
    const size_t k = minOf(n - i, TX_RING - txHead_);
    memcpy(stage + i, ring_ + txHead_, k);
    txHead_ = (txHead_ + k) % TX_RING;
    i += k;
  }
  txCount_ -= n;
  hw_.write(EP_TX, stage, (uint32_t)n);
}

void Link::clear() {
  holdForReset_ = false;
  rxLen_ = rxPos_ = 0;
  for (int i = 0; i < 64 && hw_.rxReady(EP_RX) >= 0; i++) hw_.read(EP_RX, nullptr, 0);
  discardOutput();
}

void Link::discardOutput() {
  txHead_ = txCount_ = 0;
  flushPending_ = zlpOwed_ = false;
  // Reset controller output state even when no packet is in flight (for example, pacing
  // retained from a stream abandoned between packets).
  hw_.abortTx(EP_TX);
}

}  // namespace gwusb
