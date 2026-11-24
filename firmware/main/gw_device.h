// gw_device.h - the Greaseweazle-compatible floppy controller on the native USB port.
// Wires lib/GwProtocol to TinyUSB CDC and to media (the disk sets). See
// docs/greaseweazle-protocol.md for the protocol and the USB identity decisions.
#pragma once
#include <stdint.h>

#include "GwProtocol.h"

namespace gwdev {

// Starts USB (VID:PID 1209:4D69, product "Greaseweazle") and the protocol task.
bool begin();

// For the console.
gw::Device::Status status();
bool usbMounted();
void setJitter(bool on);  // console "opt jitter"
bool jitter();

}  // namespace gwdev
