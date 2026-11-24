// button.cpp - see button.h.
#include "button.h"

#include <Arduino.h>

namespace button {

namespace {
constexpr int PIN = 0;  // BOOT
diskset::Button deb(50, 1500);
}  // namespace

void begin() { pinMode(PIN, INPUT_PULLUP); }

diskset::Button::Event poll() { return deb.update(digitalRead(PIN) == LOW, millis()); }

}  // namespace button
