// activity_led.cpp - see activity_led.h.
#include "activity_led.h"

#include <stdlib.h>

#include <atomic>

#include "JsonAlloc.h"
#include "app.h"
#include "console.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "gw_device.h"
#include "media.h"
#include "pins.h"
#include "settings_nvs.h"

namespace activityled {

namespace {

constexpr ledc_mode_t MODE = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t TIMER = LEDC_TIMER_0;
constexpr ledc_channel_t CHANNEL = LEDC_CHANNEL_0;
constexpr uint32_t FULL = 1 << 10;  // 10-bit duty: 1024 = on all the time
constexpr uint32_t FLASH_MS = 300;
constexpr int FLASHES = 3;

bool ready = false;
// The loop task writes these; any task reads them.
std::atomic<int> percent{100};
std::atomic<bool> lit{false};
std::atomic<uint32_t> onCount{0}, onMsDone{0}, litSince{0};
std::atomic<bool> testWanted{false};
// The loop task's own.
uint32_t shownDuty = UINT32_MAX;
bool testing = false;
uint32_t testStart = 0;

void output(bool on) {
  const int pct = percent.load();
  const uint32_t duty = on ? (uint32_t)pct * FULL / 100 : 0;
  if (duty != shownDuty && ready) {
    shownDuty = duty;
    ledc_set_duty(MODE, CHANNEL, duty);
    ledc_update_duty(MODE, CHANNEL);
  }
  const bool now = duty > 0;
  if (now == lit.load()) return;
  if (now) {
    litSince = millis();
    onCount++;
  } else {
    onMsDone += millis() - litSince.load();
  }
  lit = now;
}

void printStatus(console::Out &out) {
  JsonDoc d;
  state(d.to<JsonObject>());
  JsonObjectConst f = d["front"];
  out.printf("led: drive light %s, brightness %d%%; lit %lu times, %lu ms since boot%s\n",
             f["on"].as<bool>() ? "on" : "off", f["duty"].as<int>(), (unsigned long)f["onCount"].as<uint32_t>(),
             (unsigned long)f["onMs"].as<uint32_t>(), ready ? "" : " (the output couldn't be set up)");
}

bool cmdLed(const console::Args &a, console::Out &out) {
  if (a.size() < 2) {
    printStatus(out);
    return true;
  }
  if (a[1] != "test") return false;
  out.println(test() ? "led: flashing the drive light 3 times"
                     : "led: the brightness is 0, so there is nothing to see (set leds.front)");
  return true;
}

}  // namespace

bool test() {
  if (percent.load() == 0) return false;
  testWanted = true;
  return true;
}

void state(JsonObject o) {
  JsonObject f = o["front"].to<JsonObject>();
  const bool on = lit.load();
  f["on"] = on;
  f["duty"] = percent.load();
  f["onCount"] = onCount.load();
  f["onMs"] = onMsDone.load() + (on ? millis() - litSince.load() : 0);
}

void service(const gw::Device::Status &g, bool on) {
  // g was read without a lock, as for the status LED: a stale bit only delays the light by a pass.
  const bool active = (g.reading || g.writing) && media::present();
  if (!on) {
    if (!testing && !testWanted.load() && !active) output(false);
    return;
  }
  const uint32_t now = millis();
  if (testWanted.exchange(false)) {
    testing = true;
    testStart = now;
    output(false);  // so the first flash is a flash, even if the light was on
  }
  if (testing) {
    const uint32_t step = (now - testStart) / FLASH_MS;  // off, on, off, on, off, on, off
    if (step < 2 * FLASHES + 1) {
      output(step % 2 == 1);
      return;
    }
    testing = false;
  }
  output(active);
}

void begin() {
  settings::Registry &r = settings::registry();
  r.addGroup({"leds", "Lights", "The red drive light on the front panel.", "led", 16});
  settings::Def d;
  d.key = "leds.front";
  d.label = "Drive light";
  d.tip = "How bright the red drive light is while the disk is read or written. 0 turns it off.";
  d.type = settings::Type::Int;
  d.def = "100";
  d.min = 0;
  d.max = 100;
  d.unit = "%";
  d.order = 1;
  r.add(d);
  r.onChange("leds.front", [](const settings::Def &, const std::string &v) { percent = atoi(v.c_str()); }, true);

  pins::claimActivityLed();
  ledc_timer_config_t t = {};
  t.speed_mode = MODE;
  t.duty_resolution = LEDC_TIMER_10_BIT;
  t.timer_num = TIMER;
  t.freq_hz = 5000;
  t.clk_cfg = LEDC_AUTO_CLK;
  ledc_channel_config_t c = {};
  c.gpio_num = pins::ACTIVITY_LED;
  c.speed_mode = MODE;
  c.channel = CHANNEL;
  c.timer_sel = TIMER;
  c.duty = 0;
  ready = ledc_timer_config(&t) == ESP_OK && ledc_channel_config(&c) == ESP_OK;
  // The ESP32-S3's default, set explicitly: the LED has no resistor and was tested like this.
  // Never raise it to GPIO_DRIVE_CAP_3.
  gpio_set_drive_capability(pins::ACTIVITY_LED, GPIO_DRIVE_CAP_2);
  if (!ready) CONSOLE.println("  ! drive light: PWM setup failed");

  console::add({"led", "[test]", "the red drive light: state, counters; flash it",
                "Show the front panel's drive light, or flash it three times.", "diagnostics", console::WEB, cmdLed});
}

}  // namespace activityled
