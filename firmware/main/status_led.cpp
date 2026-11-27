// status_led.cpp - see status_led.h.
#include "status_led.h"

#include "app.h"
#include "gw_device.h"
#include "led_strip.h"
#include "media.h"
#include "pins.h"

namespace statusled {

namespace {

constexpr gpio_num_t PIN = pins::STATUS_LED;
// WS2812 brightness is linear in the PWM value: 2% = 5, 1% = 3 (of 255).
constexpr uint8_t ACTIVE = 5, IDLE = 3;

enum class Colour : uint8_t { Off, Blue, Green, Red, Saving, Unknown };

Colour shown = Colour::Unknown;
led_strip_handle_t strip = nullptr;

void rgb(uint8_t r, uint8_t g, uint8_t b) {
  if (!strip) return;
  led_strip_set_pixel(strip, 0, r, g, b);
  led_strip_refresh(strip);
}

void show(Colour c) {
  if (c == shown) return;
  shown = c;
  switch (c) {
    case Colour::Red: rgb(ACTIVE, 0, 0); break;
    case Colour::Saving: rgb(IDLE, 0, 0); break;
    case Colour::Green: rgb(0, ACTIVE, 0); break;
    case Colour::Blue: rgb(0, 0, IDLE); break;
    default: rgb(0, 0, 0); break;
  }
}

}  // namespace

const char *colourName() {
  switch (shown) {
    case Colour::Red: return "red";
    case Colour::Saving: return "saving";
    case Colour::Green: return "green";
    case Colour::Blue: return "blue";
    default: return "off";
  }
}

void begin() {
  led_strip_config_t cfg = {};
  cfg.strip_gpio_num = PIN;
  cfg.max_leds = 1;
  cfg.led_model = LED_MODEL_WS2812;
  cfg.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB;
  led_strip_rmt_config_t rmt = {};
  rmt.clk_src = RMT_CLK_SRC_DEFAULT;
  rmt.resolution_hz = 10 * 1000 * 1000;
  if (led_strip_new_rmt_device(&cfg, &rmt, &strip) != ESP_OK) {
    strip = nullptr;
    CONSOLE.println("  ! status LED: RMT setup failed");
  }
  show(Colour::Off);
}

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
