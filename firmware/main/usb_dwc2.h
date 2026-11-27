// usb_dwc2.h - the ESP32-S3's USB OTG controller (Synopsys DWC2, Full Speed, internal PHY) as a
// packet-level device controller for lib/GwUsb.
//
// A port of the Greaseweazle firmware's DWC-OTG driver (src/usb/hw_dwc_otg.c, Keir Fraser,
// Unlicense). Like the original it is polled: process() handles the controller's events. The
// interrupt only wakes the task that polls (it masks itself until enableInterrupt()), so the
// registers are touched by that one task and nothing else.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "GwUsb.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace usbdwc2 {

constexpr int32_t PACE_LEGACY = -1;

class Dwc2 : public gwusb::Hw {
public:
  // Power up the PHY and the controller and connect to the bus. Call from the task that will
  // poll: the interrupt is allocated on its core and notifies it.
  bool begin(TaskHandle_t notify);
  // Re-arm the wake-up interrupt (the handler masks it each time it fires).
  void enableInterrupt();
  // Call often (every task loop): reloads a bulk IN packet the controller has lost.
  void service();
  // The bus has been idle for 3 ms (DSTS.SUSPSTS): no host is driving it. The board has no VBUS
  // sense, so this is how an unplugged cable (or a sleeping computer) shows. USB task only.
  bool suspended() const;
  // Controller and endpoint state, for the console's "usb" command.
  void describe(char *out, size_t n);
  // Diagnostic control, called by the USB task only. -1 uses the original two-tick wait;
  // 0..2000 specifies a minimum microsecond gap (0 disables pacing).
  void setPacingUs(int32_t us);
  // Maximum full-size packets per bulk IN controller transfer (1..6), USB task only.
  void setPacketLimit(uint32_t packets);
  // Bulk payload per packet (63 or 64), leaving the endpoint descriptor MPS at 64.
  void setPacketBytes(uint32_t bytes);

  bool process(gwusb::Core &core) override;
  void setAddress(uint8_t addr) override;
  void configureEp(uint8_t ep, gwusb::EpType type, uint16_t mps) override;
  int rxReady(uint8_t ep) override;
  void read(uint8_t ep, void *buf, uint32_t len) override;
  bool txReady(uint8_t ep) override;
  void write(uint8_t ep, const void *buf, uint32_t len) override;
  uint32_t txMax(uint8_t ep) override;
  void abortTx(uint8_t ep) override;
  void stall(uint8_t ep) override;
  void clearHalt(uint8_t ep) override;
};

}  // namespace usbdwc2
