// audio_out.cpp - see audio_out.h.
#include "audio_out.h"

#include <string.h>

#include <atomic>

#include "DriveSynth.h"
#include "app.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "pins.h"

namespace audioout {

namespace {

const char *TAG = "audio";
i2s_chan_handle_t tx = nullptr;
bool on = false;
std::atomic<bool> feeding{false};
std::atomic<uint32_t> underrunCount{0};
EXT_RAM_BSS_ATTR int16_t zeros[DMA_FRAMES];  // i2s_channel_write copies it into the DMA buffers

// The DMA queue ran dry (auto_clear then sends zeros). Counted only while samples are expected.
bool IRAM_ATTR onEmpty(i2s_chan_handle_t, i2s_event_data_t *, void *) {
  if (feeding.load(std::memory_order_relaxed)) underrunCount.fetch_add(1, std::memory_order_relaxed);
  return false;
}

void silence(uint32_t frames) {
  size_t done;
  while (frames) {
    const uint32_t n = frames < DMA_FRAMES ? frames : DMA_FRAMES;
    i2s_channel_write(tx, zeros, n * sizeof(int16_t), &done, 200);
    frames -= n;
  }
}

constexpr uint32_t framesFor(uint32_t ms) { return dsynth::RATE * ms / 1000; }

}  // namespace

bool begin() {
  pins::claimAmp();
  gpio_set_level(pins::AMP_SD, 0);  // pins::idle() made it an output, low: the amplifier sleeps
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  cc.dma_desc_num = DMA_BUFS;
  cc.dma_frame_num = DMA_FRAMES;
  cc.auto_clear = true;  // an underrun is silence, not a repeated buffer
  if (i2s_new_channel(&cc, &tx, nullptr) != ESP_OK) {
    ESP_LOGE(TAG, "no I2S channel: the drive runs without sound");
    tx = nullptr;
    return false;
  }
  i2s_std_config_t sc = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(dsynth::RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
      .gpio_cfg = {.mclk = I2S_GPIO_UNUSED,
                   .bclk = pins::I2S_BCLK,
                   .ws = pins::I2S_LRC,
                   .dout = pins::I2S_DOUT,
                   .din = I2S_GPIO_UNUSED,
                   .invert_flags = {}},
  };
  // Mono to both slots: whichever slot the amplifier plays (its SD_MODE pin, DESIGN §10).
  sc.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
  i2s_event_callbacks_t cb = {};
  cb.on_send_q_ovf = onEmpty;
  if (i2s_channel_init_std_mode(tx, &sc) != ESP_OK || i2s_channel_register_event_callback(tx, &cb, nullptr) != ESP_OK) {
    ESP_LOGE(TAG, "the I2S channel couldn't be set up: the drive runs without sound");
    i2s_del_channel(tx);
    tx = nullptr;
    return false;
  }
  return true;
}

bool ok() { return tx != nullptr; }
bool running() { return on; }

bool start() {
  if (!tx) return false;
  if (on) return true;
  if (i2s_channel_enable(tx) != ESP_OK) return false;
  delay(30);  // the clocks run (auto_clear sends zeros) before the amplifier wakes: no pop
  gpio_set_level(pins::AMP_SD, 1);
  // The whole queue filled with silence: from here on, running dry means the task was late.
  silence(DMA_BUFS * DMA_FRAMES);
  on = true;
  feeding = true;
  return true;
}

void write(const int16_t *pcm, size_t frames) {
  if (!on) return;
  size_t done;
  i2s_channel_write(tx, pcm, frames * sizeof(int16_t), &done, 200);
}

void stop() {
  if (!on) return;
  // Silence for longer than the DMA queue: everything has played, and the last ~20 ms are zeros.
  silence(DMA_BUFS * DMA_FRAMES + framesFor(20));
  feeding = false;
  gpio_set_level(pins::AMP_SD, 0);
  delay(5);
  i2s_channel_disable(tx);
  on = false;
}

uint32_t underruns() { return underrunCount.load(std::memory_order_relaxed); }

}  // namespace audioout
