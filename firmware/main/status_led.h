// status_led.h - the WS2812 RGB LED on GPIO48 shows the drive state:
//   red   (2%)  the host is writing
//   red   (1%)  written sectors not yet saved to flash (don't unplug)
//   green (2%)  the host is reading a disk
//   blue  (1%)  a disk is inserted (idle)
//   off         no disk
// Call service() on every loop() pass; the LED is only rewritten when the colour changes.
#pragma once
#include "GwProtocol.h"

namespace statusled {

void begin();
// g: this pass's gwdev::status(), the same reading the drive light gets (main.cpp).
void service(const gw::Device::Status &g);
// What it shows now: "off", "blue", "green", "red" or "saving" (red 1%: not yet saved).
const char *colourName();

}  // namespace statusled
