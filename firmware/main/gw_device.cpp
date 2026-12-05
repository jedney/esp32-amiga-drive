// gw_device.cpp - see gw_device.h.
//
// USB: the Greaseweazle firmware's own USB stack, ported (lib/GwUsb for the device core and the
// CDC-ACM link, main/usb_dwc2.* for the ESP32-S3's DWC2 controller). One task, pinned to core 0,
// owns the controller: it polls it, runs the protocol, and polls it again while the protocol
// waits out a mechanical delay. The controller's interrupt only wakes that task. Nothing else
// touches USB, so there are no cross-task or cross-core races (an earlier TinyUSB-based version
// could stall its IN endpoint for good under back-to-back flux reads).
#include "gw_device.h"

#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_memory_utils.h>
#include <esp_timer.h>
#include <atomic>
#include <cstdlib>
#include <new>
#include <utility>

#include "GwUsb.h"
#include "app.h"
#include "console.h"
#include "settings_nvs.h"
#include "drive_log.h"
#include "media.h"
#include "sound.h"
#include "usb_dwc2.h"

namespace gwdev {

namespace {

constexpr size_t TRACK_BITS = 25000, SECTORS = 22 * 512;
constexpr size_t FLUX_IN = 160 * 1024, PLL_BITS = 96 * 1024;

gw::Device *dev = nullptr;
char serial[2 + 12 + 1];

usbdwc2::Dwc2 hw;
gwusb::Identity identity;
gwusb::Core *core = nullptr;
gwusb::Link *link = nullptr;
volatile bool started = false, startFailed = false;

// Console "usb": the controller's registers are read by the protocol task (only it touches USB).
std::atomic<bool> snapRequested{false}, snapReady{false};
constexpr int32_t NO_PACE_REQUEST = INT32_MIN;
std::atomic<int32_t> paceRequested{NO_PACE_REQUEST};
std::atomic<uint32_t> packetsRequested{0};
std::atomic<uint32_t> packetBytesRequested{0};
std::atomic<bool> busSuspended{true};  // written by the USB task, read by anyone
EXT_RAM_BSS_ATTR char snap[1024];  // only written for the console command

void serviceHw() {
  const uint32_t bytes = packetBytesRequested.exchange(0);
  if (bytes) hw.setPacketBytes(bytes);
  const uint32_t packets = packetsRequested.exchange(0);
  if (packets) hw.setPacketLimit(packets);
  const int32_t pace = paceRequested.exchange(NO_PACE_REQUEST);
  if (pace != NO_PACE_REQUEST) hw.setPacingUs(pace);
  hw.service();
  busSuspended = hw.suspended();
  if (snapRequested) {
    hw.describe(snap, sizeof snap);
    snapRequested = false;
    snapReady = true;
  }
}

// ------------------------------------------------------------------------- adapters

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

// Drive operations -> the event log (which calls the sound hook and prints from the loop task);
// SeekStart straight to the sounds.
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
      case gw::Ev::CommsReset: eventlog::post(T::CommsReset, e.a); break;
      case gw::Ev::Abandoned: eventlog::post(T::Abandoned, e.a); break;
      case gw::Ev::Params: eventlog::post(T::Params, e.a, e.b, e.c, e.d); break;
      // Not logged: only the head-step sound needs it, as the steps start (a zero-wait post).
      case gw::Ev::SeekStart: sound::seek(e.a, e.b, e.d); break;
    }
  }
};

// Mechanical delays (step, settle, motor spin-up) keep USB serviced: control requests are
// answered and queued output keeps flowing while the protocol waits. (The protocol itself is not
// re-entered: a clear-comms seen here only raises its flag.)
struct RtosPlatform : gw::Platform {
  uint32_t micros() override { return (uint32_t)esp_timer_get_time(); }
  void delayUs(uint32_t us) override {
    const int64_t end = esp_timer_get_time() + us;
    for (;;) {
      const int64_t left = end - esp_timer_get_time();
      if (left <= 0) return;
      if (left < 1000) {
        delayMicroseconds((uint32_t)left);
        return;
      }
      link->poll();
      serviceHw();
      hw.enableInterrupt();
      ulTaskNotifyTake(pdTRUE, 1);  // a USB event, or the next tick
    }
  }
};

MediaDrive drive;
RtosPlatform platform;
Logger logger;

void task(void *) {
  // Apply the saved choice on the owning task before begin() connects USB to the host.
  const uint32_t bytes = packetBytesRequested.exchange(0);
  if (bytes) hw.setPacketBytes(bytes);
  if (!hw.begin(xTaskGetCurrentTaskHandle())) {
    startFailed = true;
    vTaskDelete(nullptr);
  }
  started = true;
  for (;;) {
    link->poll();
    dev->process();
    serviceHw();
    // Sleep until the controller has something for us (its interrupt), or for one tick, which
    // keeps the protocol's own timers (watchdog) running.
    hw.enableInterrupt();
    ulTaskNotifyTake(pdTRUE, 1);
  }
}

uint8_t *psram(size_t n) {
  uint8_t *p = (uint8_t *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : (uint8_t *)malloc(n);
}

// The USB path's own objects (the protocol, the device core, the link with its 4 KB IN ring) in
// internal RAM whatever their size: the protocol task touches them on every packet, and a plain
// `new` sends anything over CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL to PSRAM. Never freed. PSRAM
// only if internal RAM has no room (slower, but the drive still works).
template <typename T, typename... A> T *newInternal(A &&...a) {
  void *p = heap_caps_aligned_alloc(alignof(T), sizeof(T), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!p) {
    CONSOLE.printf("  ! gw: no internal RAM for a USB object (%u bytes); using PSRAM\n", (unsigned)sizeof(T));
    p = heap_caps_aligned_alloc(alignof(T), sizeof(T), MALLOC_CAP_8BIT);
  }
  return p ? new (p) T(std::forward<A>(a)...) : nullptr;
}

}  // namespace

namespace {
bool cmdUsb(const console::Args &args, console::Out &out) {
  if (args.size() == 3 && args[1] == "packet") {
    if (args[2] != "63" && args[2] != "64") return false;
    std::string err;
    if (!settings::registry().set("usb.packet", args[2], &err)) {
      out.printf("  ! %s\n", err.c_str());
      return true;
    }
    for (int i = 0; i < 200 && packetBytesRequested != 0; i++) delay(1);
    if (packetBytesRequested != 0) {
      out.println("Packet size saved, but the USB task did not apply it within 200 ms.");
      return true;
    }
    out.printf("USB packet size saved: %s bytes (kept after restart).\n", args[2].c_str());
  } else if (args.size() == 3 && args[1] == "batch") {
    char *end = nullptr;
    const long n = std::strtol(args[2].c_str(), &end, 10);
    if (end == args[2].c_str() || *end || n < 1 || n > 6) return false;
    packetsRequested = (uint32_t)n;
    for (int i = 0; i < 200 && packetsRequested != 0; i++) delay(1);
    if (packetsRequested != 0) {
      out.println("USB task did not apply the batch request within 200 ms.");
      return true;
    }
  } else if (args.size() == 3 && args[1] == "pace") {
    int32_t us = usbdwc2::PACE_LEGACY;
    if (args[2] != "legacy") {
      char *end = nullptr;
      const long n = std::strtol(args[2].c_str(), &end, 10);
      if (end == args[2].c_str() || *end || n < 0 || n > 2000) return false;
      us = (int32_t)n;
    }
    paceRequested = us;
    for (int i = 0; i < 200 && paceRequested != NO_PACE_REQUEST; i++) delay(1);
    if (paceRequested != NO_PACE_REQUEST) {
      out.println("USB task did not apply the pacing request within 200 ms.");
      return true;
    }
  } else if (args.size() != 1) {
    return false;
  }
  printUsb(out);
  return true;
}

void registerSettingsAndCommands() {
  settings::Registry &r = settings::registry();
  settings::Def d;
  d.key = "drive.jitter";
  d.label = "Read jitter";
  d.tip = "Move each recorded transition by up to 42 ns when the emulator reads, like a real drive. "
          "A test aid; only until the next restart.";
  d.type = settings::Type::Bool;
  d.def = "off";
  d.session = true;
  d.advanced = true;
  d.order = 4;
  r.add(d);
  r.onChange("drive.jitter", [](const settings::Def &, const std::string &v) { setJitter(v == "on"); }, true);

  r.addGroup({"usb", "USB", "Compatibility with the computer connected over USB.", "plug", 70});
  settings::Def packet;
  packet.key = "usb.packet";
  packet.label = "USB packet size";
  packet.tip = "Use 63 bytes for the Windows USB workaround. Try 64 bytes if another computer "
               "has compatibility problems. Close the emulator before changing this setting. "
               "Kept after a restart.";
  packet.type = settings::Type::Enum;
  packet.def = "63";
  packet.options = {{"63", "63 bytes (default)", ""}, {"64", "64 bytes", ""}};
  packet.advanced = true;
  packet.order = 1;
  r.add(packet);
  r.onChange("usb.packet", [](const settings::Def &, const std::string &v) {
    packetBytesRequested = v == "64" ? 64 : 63;
  }, true);
  console::add({"usb", "[pace <0..2000|legacy> | batch <1..6> | packet <63|64>]", "USB state and saved packet size",
                "Packet size is kept after a restart; pacing and batch tests are temporary. "
                "Close the emulator before changing packet size.", "diagnostics", 0, cmdUsb});
}
}  // namespace

bool begin() {
  gw::Buffers b{psram(TRACK_BITS), TRACK_BITS, psram(SECTORS), SECTORS,
                psram(FLUX_IN),    FLUX_IN,    psram(PLL_BITS), PLL_BITS};
  if (!b.trackBits || !b.sectors || !b.fluxIn || !b.pllBits) {
    CONSOLE.println("  ! gw: out of memory");
    return false;
  }
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(serial, sizeof serial, "GW%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3],
           mac[4], mac[5]);
  identity.manufacturer = "Retro Amiga Drive";
  identity.product = "Greaseweazle";
  identity.serial = serial;
  core = newInternal<gwusb::Core>(hw, identity);
  link = core ? newInternal<gwusb::Link>(hw, *core) : nullptr;

  gw::Identity id;
  id.usb_buf_kb = 4;  // the link's IN ring
  dev = link ? newInternal<gw::Device>(*link, drive, platform, b, &logger, id) : nullptr;
  if (!dev) {
    CONSOLE.println("  ! gw: out of memory");
    return false;
  }
  link->setClearCommsHandler(
      [](void *d, bool busReset) {
        if (busReset) ((gw::Device *)d)->requestBusReset();
        else ((gw::Device *)d)->requestCommsReset();
      },
      dev);

  registerSettingsAndCommands();
  // Core 0, alone with the protocol; the console, storage and (later) network run on core 1.
  xTaskCreatePinnedToCore(task, "gw", 8192, nullptr, 3, nullptr, 0);
  for (int i = 0; i < 500 && !started && !startFailed; i++) delay(1);
  if (!started) {
    CONSOLE.println("  ! gw: USB controller failed to start");
    return false;
  }
  CONSOLE.printf("Greaseweazle-compatible device on native USB: %04X:%04X serial %s, %lu Hz\n",
                 identity.vid, identity.pid, serial, (unsigned long)gw::SAMPLE_FREQ);
  return true;
}

gw::Device::Status status() { return dev ? dev->status() : gw::Device::Status{}; }
// Configured, and the host is driving the bus. Without VBUS sense, an unplugged cable leaves the
// device "configured" but suspends the bus within 3 ms; a sleeping computer suspends it too.
bool usbMounted() { return link && link->configured() && !busSuspended; }
const char *usbSerial() { return serial; }
bool usbStarted() { return started && !startFailed; }
bool hostDtr() { return core && core->dtr(); }

// FloppyBridge and the gw tools raise DTR while they have the port open. On Linux and macOS
// FloppyBridge leaves it raised after closing (it clears HUPCL), so DTR alone could show a closed
// emulator as connected; FloppyBridge also polls the drive at least every 3 s while open. Both
// together mean an emulator (or tool) is using the drive.
bool emulatorConnected() {
  return usbMounted() && hostDtr() && dev && dev->status().idleMs < EMULATOR_IDLE_MS;
}

void logHostChanges() {
  enum Host : uint8_t { NONE, PC, EMULATOR };
  static Host logged = NONE, seen = NONE;
  static uint32_t since = 0;
  const Host now = emulatorConnected() ? EMULATOR : usbMounted() ? PC : NONE;
  if (now != seen) {
    seen = now;
    since = millis();
    return;
  }
  if (now == logged || millis() - since < 1000) return;
  if (now == NONE) CONSOLE.println("usb: no computer (the cable is out, or the computer is off or asleep)");
  else if (now == PC && logged == EMULATOR) CONSOLE.println("usb: the emulator stopped using the drive");
  else if (now == PC) CONSOLE.println("usb: connected to a computer");
  else CONSOLE.println("usb: an emulator is using the drive");
  logged = now;
}

void printUsb(console::Out &out) {
  if (!link) return;
  const gw::Device::Status g = dev->status();
  snapReady = false;
  snapRequested = true;
  for (int i = 0; i < 200 && !snapReady; i++) delay(1);
  const char *hwState = snapReady ? snap : "(no answer from the USB task within 200 ms)";
  const uint8_t *st = core->lastStalledRequest();
  out.printf("control requests stalled: %lu (last setup: %02x %02x %02x%02x %02x%02x %02x%02x)\n",
                 (unsigned long)core->stalledRequests(), st[0], st[1], st[3], st[2], st[5], st[4],
                 st[7], st[6]);
  out.printf("link: %s  baud %lu  queued for the host %u bytes\n"
                 "protocol: %s  stream bytes %lu  output buffer %lu bytes\n"
                 "controller: %s\n",
                 link->configured() ? "configured" : "not configured",
                 (unsigned long)core->baud(), (unsigned)link->txQueued(),
                 g.reading ? "reading" : g.writing ? "writing" : g.streaming ? "busy" : "waiting for a command",
                 (unsigned long)g.streamBytes, (unsigned long)g.txPending, hwState);
}
void printPlacement(console::Out &out) {
  auto where = [](const void *p) { return !p ? "none" : esp_ptr_external_ram(p) ? "PSRAM" : "internal"; };
  out.printf("USB objects: protocol %s (%u bytes), core %s (%u), link %s (%u)\n", where(dev),
             (unsigned)sizeof(gw::Device), where(core), (unsigned)sizeof(gwusb::Core), where(link),
             (unsigned)sizeof(gwusb::Link));
}
void setJitter(bool on) { if (dev) dev->setJitter(on); }
bool jitter() { return dev && dev->jitter(); }

}  // namespace gwdev
