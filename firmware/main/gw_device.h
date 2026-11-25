// gw_device.h - the Greaseweazle-compatible floppy controller on the native USB port.
// Wires lib/GwProtocol to the USB link (lib/GwUsb, main/usb_dwc2.*) and to media (the disk
// sets). See docs/greaseweazle-protocol.md for the protocol and the USB identity decisions.
#pragma once
#include <stdint.h>

#include "GwProtocol.h"

namespace gwdev {

// Starts USB (VID:PID 1209:4D69, product "Greaseweazle") and the protocol task.
bool begin();

// For the console.
gw::Device::Status status();
bool usbMounted();
// DTR raised by the program that has the port open (no effect on the protocol).
bool hostDtr();
// "Emulator connected": DTR raised and a command within EMULATOR_IDLE_MS.
constexpr uint32_t EMULATOR_IDLE_MS = 5000;
bool emulatorConnected();
void printUsb();  // console "usb": link and controller state
void setJitter(bool on);  // console "opt jitter"
bool jitter();

}  // namespace gwdev
