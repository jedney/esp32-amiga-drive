// hwtest.h - TEMPORARY bring-up test for the I2S amplifier.
//
// A rough smoke test that the wiring in pins.h works; the sound driver replaces this file. The
// SD card and the RFID reader have their own drivers (sdcard.*, rfid.*; console `sd`, `rfid`).
// Run from the console in the main task: `hw beep`. It ends with a line
// "HWTEST <name> PASS|FAIL: <reason>" and returns every pin it
// used to its idle state (pins::idle()). It prints to CONSOLE; while it runs as a console
// command, console::run() also passes that output to the caller's Out.
#pragma once

#include <string>

namespace hwtest {

void begin();  // registers the `hw` console command
void run(const std::string &what, const std::string &arg, const std::string &arg2);

}  // namespace hwtest
