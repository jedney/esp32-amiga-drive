// button.cpp - see button.h.
#include "button.h"

#include "app.h"
#include "pins.h"

namespace button {

namespace {
constexpr gpio_num_t PIN = pins::BUTTON;
diskset::Button deb(50, 1500, 10000);
}  // namespace

void begin() {
  gpio_config_t c = {};
  c.pin_bit_mask = 1ULL << PIN;
  c.mode = GPIO_MODE_INPUT;
  c.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&c);
}

diskset::Button::Event poll() { return deb.update(gpio_get_level(PIN) == 0, millis()); }

}  // namespace button
