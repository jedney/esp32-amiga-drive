// status_led.cpp - see status_led.h.
#include "status_led.h"

#include <Arduino.h>

#include "gw_device.h"
#include "media.h"

namespace statusled {

namespace {

constexpr uint8_t PIN = 48;
// WS2812 brightness is linear in the PWM value: 2% = 5, 1% = 3 (of 255).
constexpr uint8_t ACTIVE = 5, IDLE = 3;

enum class Colour : uint8_t { Off, Blue, Green, Red, Saving, Unknown };

Colour shown = Colour::Unknown;

void show(Colour c) {
  if (c == shown) return;
  shown = c;
  switch (c) {
    case Colour::Red: rgbLedWrite(PIN, ACTIVE, 0, 0); break;
    case Colour::Saving: rgbLedWrite(PIN, IDLE, 0, 0); break;
    case Colour::Green: rgbLedWrite(PIN, 0, ACTIVE, 0); break;
    case Colour::Blue: rgbLedWrite(PIN, 0, 0, IDLE); break;
    default: rgbLedWrite(PIN, 0, 0, 0); break;
  }
}

}  // namespace

void begin() { show(Colour::Off); }

// Called every loop() pass (~2 ms): the LED mirrors the activity as it happens, no hold time.
void service() {
  // Read without a lock: a stale bit only delays the colour by one pass.
  const gw::Device::Status g = gwdev::status();
  if (g.writing) show(Colour::Red);
  else if (g.reading) show(Colour::Green);
  else if (media::unsaved()) show(Colour::Saving);  // don't unplug: still saving to flash
  else if (media::present()) show(Colour::Blue);
  else show(Colour::Off);
}

}  // namespace statusled
