// hwtest.cpp - see hwtest.h. TEMPORARY: rough bring-up tests, to be replaced by the real drivers.
#include "hwtest.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "console.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "pins.h"

namespace hwtest {

namespace {

void result(const char *name, bool pass, const char *why) {
  CONSOLE.printf("HWTEST %s %s: %s\n", name, pass ? "PASS" : "FAIL", why);
}

// ------------------------------------------------------------------ amplifier (MAX98357A, I2S)
constexpr uint32_t RATE = 22050;

// Plays a sine of `freq` Hz for `ms`, its amplitude (0..1) given by env(t, total) at each sample.
// Stereo with L = R: a GPIO-driven SD_MODE selects the left slot only (DESIGN §10).
bool tone(float freq, uint32_t ms, float (*env)(float t, float total)) {
  i2s_chan_handle_t tx = nullptr;
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  cc.auto_clear = true;  // underrun -> silence, not a repeated buffer
  if (i2s_new_channel(&cc, &tx, nullptr) != ESP_OK) return false;
  i2s_std_config_t sc = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg = {.mclk = I2S_GPIO_UNUSED,
                   .bclk = pins::I2S_BCLK,
                   .ws = pins::I2S_LRC,
                   .dout = pins::I2S_DOUT,
                   .din = I2S_GPIO_UNUSED,
                   .invert_flags = {}},
  };
  if (i2s_channel_init_std_mode(tx, &sc) != ESP_OK || i2s_channel_enable(tx) != ESP_OK) {
    i2s_del_channel(tx);
    return false;
  }
  EXT_RAM_BSS_ATTR static int16_t buf[256 * 2];  // i2s_channel_write copies it
  size_t done;
  auto silence = [&](uint32_t frames) {
    memset(buf, 0, sizeof buf);
    while (frames) {
      const uint32_t n = frames < 256 ? frames : 256;
      i2s_channel_write(tx, buf, n * 4, &done, 1000);
      frames -= n;
    }
  };
  silence(RATE * 30 / 1000);  // clocks running before the amp wakes: no pop
  gpio_set_level(pins::AMP_SD, 1);
  silence(RATE * 10 / 1000);

  const uint32_t total = RATE * ms / 1000;
  const float totalS = ms / 1000.0f, step = 2.0f * (float)M_PI * freq / RATE;
  float phase = 0;
  for (uint32_t i = 0; i < total;) {
    const uint32_t n = total - i < 256 ? total - i : 256;
    for (uint32_t k = 0; k < n; k++, i++) {
      const float a = env((float)i / RATE, totalS);
      const int16_t s = (int16_t)lrintf(32767.0f * a * sinf(phase));
      phase += step;
      if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
      buf[2 * k] = buf[2 * k + 1] = s;
    }
    i2s_channel_write(tx, buf, n * 4, &done, 1000);
  }
  silence(RATE * 100 / 1000);  // longer than the DMA queue (~65 ms): the tone has played out
  gpio_set_level(pins::AMP_SD, 0);
  i2s_channel_disable(tx);
  i2s_del_channel(tx);
  return true;
}

// 0 -> 100 % over the first half, 100 % -> 0 over the second.
float slide(float t, float total) {
  const float h = total / 2;
  return t < h ? t / h : (total - t) / h;
}

void testBeep() {
  CONSOLE.println("amp: 3 s, 880 Hz, volume 0 -> 100 % over 1.5 s, then back to 0");
  const bool ok = tone(880, 3000, slide);
  pins::idle();
  result("beep", ok, ok ? "played (listen: silent -> loud -> silent, no pops)" : "I2S channel setup failed");
}

}  // namespace

namespace {
bool cmdHw(const console::Args &a, console::Out &) {
  if (a.size() < 2) return false;
  run(a[1], a[2], a[3]);
  return true;
}
}  // namespace

void run(const std::string &what, const std::string &arg, const std::string &) {
  (void)arg;
  if (what == "beep") testBeep();
  else CONSOLE.println("hw beep   (the SD card and the RFID reader have their own commands: sd, rfid)");
}

void begin() {
  console::add({"hw", "beep", "bring-up test (temporary): the amplifier",
                "Hardware bring-up tests.", "diagnostics", console::SLOW, cmdHw});
}

}  // namespace hwtest
