// pins.cpp - see pins.h.
#include "pins.h"

namespace pins {

namespace {
void output(gpio_num_t pin, int level) {
  gpio_set_level(pin, level);  // latch the level first, so the pin never glitches the other way
  gpio_config_t c = {};
  c.pin_bit_mask = 1ULL << pin;
  c.mode = GPIO_MODE_OUTPUT;
  gpio_config(&c);
  gpio_set_level(pin, level);
}
}  // namespace

namespace {
bool sdClaimed = false, rfidClaimed = false, activityClaimed = false;
}

void idle() {
  output(AMP_SD, 0);    // amplifier off: no hiss or pops until the sound driver runs
  if (!activityClaimed) {  // drive light off. Not output(): gpio_config reserves the pin, and LEDC
    gpio_set_level(ACTIVITY_LED, 0);  // would then warn that another driver has it
    gpio_set_direction(ACTIVITY_LED, GPIO_MODE_OUTPUT);
  }
  if (!rfidClaimed) {
    output(RFID_RST, 0);  // RC522 in hard power-down
    output(RFID_SS, 1);   // deselected
  }
  if (!sdClaimed) output(SD_CS, 1);  // deselected
}

void claimSd() { sdClaimed = true; }
void claimRfid() { rfidClaimed = true; }
void claimActivityLed() { activityClaimed = true; }

}  // namespace pins
