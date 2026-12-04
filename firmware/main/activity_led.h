// activity_led.h - the red drive light on the front panel (pins::ACTIVITY_LED, LEDC PWM; no
// resistor, so the pin's drive strength stays at its default, GPIO_DRIVE_CAP_2).
//
// Like a real A1011's light it is on while the computer reads or writes the disk, and off
// otherwise: off too while the drive only saves its cache to storage, off with no disk. No hold
// time. Setting leds.front is its brightness (0 = never on). The status LED on GPIO48
// (status_led.*) is separate and unchanged.
#pragma once
#include <ArduinoJson.h>
#include <stdint.h>

#include "GwProtocol.h"

namespace activityled {

// The leds.front setting, the `led` command, the PWM output.
void begin();
// The loop task, every pass, twice, around the status LED's service() and with the same reading
// g of gwdev::status(): first with on = false (only turns the light off), then with on = true
// (mirrors the activity, or runs the flash test). So the light goes off before the status LED
// changes and on after it, and a reader in between never sees "saving" with the light on.
void service(const gw::Device::Status &g, bool on);
// Flashes the light 3 times (300 ms on, 300 ms off) at the set brightness, then goes back to
// mirroring. Any task. False when the brightness is 0 (nothing would show).
bool test();

// The `leds` state provider: {front:{on, duty (percent), onCount, onMs}}. onCount and onMs
// count since boot: off -> lit transitions and time lit.
void state(JsonObject out);

}  // namespace activityled
