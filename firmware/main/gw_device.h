// gw_device.h - the Greaseweazle-compatible floppy controller on the native USB port.
// Wires lib/GwProtocol to the USB link (lib/GwUsb, main/usb_dwc2.*) and to media (the disk
// sets). See docs/greaseweazle-protocol.md for the protocol and the USB identity decisions.
#pragma once
#include <stdint.h>

#include "GwProtocol.h"
#include "app.h"

namespace gwdev {

// Starts USB (VID:PID 1209:4D69, product "Greaseweazle") and the protocol task; registers the
// drive.jitter and persistent usb.packet settings, and the `usb` command (after settings::begin()).
bool begin();

// For the console.
gw::Device::Status status();
bool usbMounted();
// The USB serial number: "GW" + the chip MAC ("" before begin()).
const char *usbSerial();
// The USB controller and the protocol task started (the firmware update's self-check).
bool usbStarted();
// DTR raised by the program that has the port open (no effect on the protocol).
bool hostDtr();
// "Emulator connected": DTR raised and a command within EMULATOR_IDLE_MS.
constexpr uint32_t EMULATOR_IDLE_MS = 5000;
bool emulatorConnected();
// Logs "usb: ..." when the PC connection or the emulator comes or goes (each state held 1 s, so
// a flicker isn't logged). Call it from the main loop: it only reads the flags above, never USB.
void logHostChanges();
void printUsb(console::Out &out);  // console "usb": link and controller state
void printPlacement(console::Out &out);  // console "mem": which RAM the protocol's objects are in
void setJitter(bool on);  // setting drive.jitter
bool jitter();

}  // namespace gwdev
