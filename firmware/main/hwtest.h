// hwtest.h - TEMPORARY bring-up tests for the RC522 RFID reader and the I2S amplifier.
//
// Rough smoke tests that the wiring in pins.h works; the real drivers (the RFID and sound
// drivers) replace this file. The SD card has its own driver (sdcard.*, console `sd`). Run from
// the console in the main task: `hw rfid [s]`, `hw beep`. Each ends with a line
// "HWTEST <name> PASS|FAIL: <reason>" and returns every pin it
// used to its idle state (pins::idle()). It prints to CONSOLE; while it runs as a console
// command, console::run() also passes that output to the caller's Out.
#pragma once

#include <string>

namespace hwtest {

void begin();  // registers the `hw` console command
void run(const std::string &what, const std::string &arg, const std::string &arg2);

}  // namespace hwtest
