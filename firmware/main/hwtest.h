// hwtest.h - TEMPORARY bring-up tests for the SD card, the RC522 RFID reader and the I2S amplifier.
//
// Rough smoke tests that the wiring in pins.h works; the real drivers (plans 08 and 10, and the
// sound driver) replace this file. Run from the console in the main task: `hw sd`, `hw rfid [s]`,
// `hw beep`. Each ends with a line "HWTEST <name> PASS|FAIL: <reason>" and returns every pin it
// used to its idle state (pins::idle()). It prints to CONSOLE; while it runs as a console
// command, console::run() also passes that output to the caller's Out.
#pragma once

#include <string>

namespace hwtest {

void begin();  // registers the `hw` console command
void run(const std::string &what, const std::string &arg, const std::string &arg2);

}  // namespace hwtest
