// diag.h - memory, task and main-loop measurements (console "mem").
#pragma once

namespace diag {

// Registers the `mem` command (after console::begin()).
void begin();

// Call once per main-loop pass: measures the longest time between passes, which is the longest
// the LEDs, the button and the touch logo have had to wait.
void loopPass();

// The main loop's steps, in order. Call stepDone() as each one ends: `mem loop` shows how long each
// took at worst. Sleep is the loop's delay(2); when that is long, other tasks had the CPU.
enum class Step { Console, Button, Media, Library, Rfid, Touch, Host, Events, StatusLed, DriveLight, Sleep, Count };
void stepDone(Step s);

}  // namespace diag
