// gw_device.h - the Greaseweazle-compatible floppy controller on the native USB port.
// Wires lib/GwProtocol to the USB link (lib/GwUsb, main/usb_dwc2.*) and to media (the disk
// sets). See docs/greaseweazle-protocol.md for the protocol and the USB identity decisions.
#pragma once
#include <stdint.h>

#include "GwProtocol.h"
#include "app.h"

namespace gwdev {

// Starts USB (VID:PID 1209:4D69, product "Greaseweazle") and the protocol task; registers the
// drive.jitter setting and the `usb` command (call after settings::begin()).
bool begin();

// For the console.
gw::Device::Status status();
bool usbMounted();
// DTR raised by the program that has the port open (no effect on the protocol).
bool hostDtr();
// "Emulator connected": DTR raised and a command within EMULATOR_IDLE_MS.
constexpr uint32_t EMULATOR_IDLE_MS = 5000;
bool emulatorConnected();
void printUsb(console::Out &out);  // console "usb": link and controller state
void setJitter(bool on);  // setting drive.jitter
bool jitter();

}  // namespace gwdev
