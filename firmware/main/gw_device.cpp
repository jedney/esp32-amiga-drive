// gw_device.cpp - see gw_device.h.
//
// USB: no Arduino USBCDC object is created. Its receive path copies every byte into a FreeRTOS
// queue and drops data when the queue is full, and its write() refuses to send unless the host
// has raised DTR; a Greaseweazle does neither. Instead this module registers the CDC interface
// with Arduino's USB core and uses TinyUSB's FIFOs directly, so the host is simply held off (NAK)
// while we are busy and nothing is lost.
#include "gw_device.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_timer.h>

#include "USB.h"
#include "app.h"
#include "drive_log.h"
#include "esp32-hal-tinyusb.h"
#include "media.h"

namespace gwdev {

namespace {

constexpr uint16_t VID = 0x1209, PID = 0x4D69;  // Greaseweazle's own (approved for this PoC)
constexpr size_t TRACK_BITS = 25000, SECTORS = 22 * 512;
constexpr size_t FLUX_IN = 160 * 1024, PLL_BITS = 96 * 1024;

gw::Device *dev = nullptr;
char serial[2 + 12 + 1];

// ------------------------------------------------------------------------- adapters

// TinyUSB casts read/write lengths to uint16_t (tusb.c tu_edpt_stream_read/write): asking for
// e.g. 128 KB would ask for 0 bytes. Never ask for more than one FIFO's worth.
constexpr size_t USB_CHUNK = 4096;

struct UsbTransport : gw::Transport {
  size_t read(uint8_t *buf, size_t max) override {
    return tud_cdc_n_read(0, buf, max < USB_CHUNK ? max : USB_CHUNK);
  }
  size_t write(const uint8_t *buf, size_t n) override {
    size_t w = tud_cdc_n_write(0, buf, n < USB_CHUNK ? n : USB_CHUNK);
    if (w < n) tud_cdc_n_write_flush(0);  // FIFO full: start sending
    return w;
  }
  void flush() override { tud_cdc_n_write_flush(0); }
  void clear() override {
    tud_cdc_n_read_flush(0);
    tud_cdc_n_write_clear(0);
  }
};

struct MediaDrive : gw::Drive {
  bool present() override { return media::present(); }
  bool writeProtected() override { return media::writeProtected(); }
  bool hd() override { return media::hd(); }
  bool diskChangeLatched() override { return media::diskChangeLatched(); }
  void stepPulse() override { media::stepPulse(); }
  uint32_t changeCount() override { return media::changeCount(); }
  bool readTrack(int track, uint8_t *buf) override { return media::readTrack(track, buf); }
  bool writeTrack(int track, const uint8_t *data, uint32_t mask, uint32_t *changed) override {
    return media::writeTrack(track, data, mask, changed);
  }
};

struct RtosPlatform : gw::Platform {
  uint32_t micros() override { return (uint32_t)esp_timer_get_time(); }
  void delayUs(uint32_t us) override {
    if (us >= 1000) vTaskDelay(pdMS_TO_TICKS(us / 1000));
    if (us % 1000) delayMicroseconds(us % 1000);
  }
};

// Drive operations -> the event log (which calls the sound hook and prints from the loop task).
struct Logger : gw::EventSink {
  void event(const gw::Event &e) override {
    using T = evlog::Type;
    const uint32_t now = millis();
    switch (e.type) {
      case gw::Ev::Select: eventlog::post(T::Select, e.a); break;
      case gw::Ev::Deselect: eventlog::post(T::Deselect, e.a); break;
      case gw::Ev::Motor: eventlog::post(T::Motor, e.a, e.b); break;
      case gw::Ev::Seek:  // stamped with the time the head started moving
        eventlog::post(T::Seek, e.a, e.b, e.c, e.d, e.e, nullptr, nullptr, now - e.e / 1000);
        break;
      case gw::Ev::Head: eventlog::post(T::Head, e.a); break;
      case gw::Ev::ReadFlux:
        eventlog::post(T::ReadFlux, e.a, e.b, e.c, e.d, e.e, nullptr, nullptr, now - e.e / 1000);
        break;
      case gw::Ev::WriteFlux: eventlog::post(T::WriteFlux, e.a, e.b, e.c, e.d, e.e); break;
      case gw::Ev::EraseFlux: eventlog::post(T::EraseFlux, e.a, e.b, 0, e.d); break;
      case gw::Ev::NoClickStep: eventlog::post(T::NoClickStep, e.a); break;
      case gw::Ev::Reset: eventlog::post(T::Reset); break;
      case gw::Ev::BusType: eventlog::post(T::BusType, e.a); break;
      case gw::Ev::Watchdog: eventlog::post(T::Watchdog); break;
      case gw::Ev::CommsReset: eventlog::post(T::CommsReset); break;
      case gw::Ev::Params: eventlog::post(T::Params, e.a, e.b, e.c, e.d); break;
    }
  }
};

UsbTransport transport;
MediaDrive drive;
RtosPlatform platform;
Logger logger;

// CDC interface descriptor, as Arduino's USBCDC registers it but with our interface string
// (Windows shows it as the port's name).
uint16_t loadDescriptor(uint8_t *dst, uint8_t *itf) {
  uint8_t str = tinyusb_add_string_descriptor("Greaseweazle");
  uint8_t d[TUD_CDC_DESC_LEN] = {
      TUD_CDC_DESCRIPTOR(*itf, str, 0x85, CFG_TUD_ENDPOINT_SIZE, 0x03, 0x84, CFG_TUD_ENDPOINT_SIZE)};
  *itf += 2;
  memcpy(dst, d, sizeof d);
  return sizeof d;
}

void task(void *) {
  for (;;) {
    dev->process();
    // Idle, or waiting for the host to drain the TX FIFO: give the CPU away for a tick.
    vTaskDelay(1);
  }
}

uint8_t *psram(size_t n) {
  uint8_t *p = (uint8_t *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : (uint8_t *)malloc(n);
}

uint32_t lastBaud = 0;

}  // namespace

bool begin() {
  gw::Buffers b{psram(TRACK_BITS), TRACK_BITS, psram(SECTORS), SECTORS,
                psram(FLUX_IN),    FLUX_IN,    psram(PLL_BITS), PLL_BITS};
  if (!b.trackBits || !b.sectors || !b.fluxIn || !b.pllBits) {
    CONSOLE.println("  ! gw: out of memory");
    return false;
  }
  gw::Identity id;
  id.usb_buf_kb = CONFIG_TINYUSB_CDC_TX_BUFSIZE / 1024;
  dev = new gw::Device(transport, drive, platform, b, &logger, id);

  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(serial, sizeof serial, "GW%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3],
           mac[4], mac[5]);
  tinyusb_enable_interface(USB_INTERFACE_CDC, TUD_CDC_DESC_LEN, loadDescriptor);
  USB.VID(VID);
  USB.PID(PID);
  USB.productName("Greaseweazle");
  USB.manufacturerName("Retro Amiga Drive");
  USB.serialNumber(serial);
  USB.firmwareVersion(0x0108);
  USB.begin();

  xTaskCreatePinnedToCore(task, "gw", 8192, nullptr, 3, nullptr, 0);
  CONSOLE.printf("Greaseweazle-compatible device on native USB: %04X:%04X serial %s, %lu Hz\n", VID,
                 PID, serial, (unsigned long)gw::SAMPLE_FREQ);
  return true;
}

gw::Device::Status status() { return dev ? dev->status() : gw::Device::Status{}; }
bool usbMounted() { return tud_mounted(); }
void setJitter(bool on) { if (dev) dev->setJitter(on); }
bool jitter() { return dev && dev->jitter(); }

}  // namespace gwdev

// TinyUSB's tud_cdc_line_coding_cb, renamed by a compile definition in the top-level
// CMakeLists.txt. A change to 10000 baud is Greaseweazle's "clear comms" signal (the gw tools
// send it on every open); everything else about the line coding is ignored.
extern "C" void gwdev_tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *lc) {
  if (itf != 0) return;
  if (lc->bit_rate != gwdev::lastBaud && lc->bit_rate == gw::BAUD_CLEAR_COMMS && gwdev::dev)
    gwdev::dev->requestCommsReset();
  gwdev::lastBaud = lc->bit_rate;
}
