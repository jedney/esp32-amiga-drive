// status_led.h - the WS2812 RGB LED on GPIO48 shows the drive state:
//   red   (2%)  the host is writing
//   red   (1%)  written sectors not yet saved to flash (don't unplug)
//   green (2%)  the host is reading a disk
//   blue  (1%)  a disk is inserted (idle)
//   off         no disk
// Call service() on every loop() pass; the LED is only rewritten when the colour changes.
#pragma once

namespace statusled {

void begin();
void service();

}  // namespace statusled
