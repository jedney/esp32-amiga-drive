/*
  main.cpp - Retro Amiga Drive firmware: module wiring, setup/loop and the UART line reader.

  The drive is a Greaseweazle-compatible floppy controller on the native USB port, used by the
  emulators' FloppyBridge plugin (docs/DESIGN.md). Version: version.txt.

  A collection ("disk set" on the console) is up to 10 disks from the library (library_store.*,
  a journal in internal storage; a fresh drive imports /disks.txt or the built-in list):
    insert <set>   eject any disk, insert disk 1 of the set
    BOOT button    eject, wait the gap, insert the next disk (wraps); hold 1.5 s = remove;
                   hold 10 s = setup network on (holding it during reset enters the ROM bootloader)
    touch logo     the logo on the front: a tap is the next disk; a hold does what touch.hold says
    RFID tag       a printed floppy's tag on the reader puts its collection in; taking it away ejects

  Console commands live in the modules that own them (console::add); `help` lists them.
  Settings are in the registry (settings_nvs.h), saved in NVS; `get` lists them.

  Build: ESP-IDF 6.1 (see README):  idf.py -p COMx build flash monitor
  Target: ESP32-S3-WROOM-1 N16R8. Console on the UART/COM port, 115200 baud.
*/
#include <esp_app_desc.h>
#include <esp_heap_caps.h>

#include <assert.h>

#include <string>

#include "activity_led.h"
#include "api.h"
#include "app.h"
#include "backup.h"
#include "button.h"
#include "catalogue.h"
#include "console.h"
#include "diag.h"
#include "drive_cmds.h"
#include "drive_log.h"
#include "gw_device.h"
#include "JsonAlloc.h"
#include "library_store.h"
#include "logtee.h"
#include "media.h"
#include "net.h"
#include "ota.h"
#include "pins.h"
#include "rfid.h"
#include "sdcard.h"
#include "settings_nvs.h"
#include "sound.h"
#include "status_led.h"
#include "storage.h"
#include "touch_logo.h"
#include "unattend.h"
#include "web.h"

// ------------------------------------------------------------------ setup / loop
// Every JSON document (JsonDoc, lib/JsonAlloc) in PSRAM, or in internal RAM if PSRAM is full.
// Without it, a document's many small blocks stay in internal RAM, the scarce kind with Wi-Fi
// up: GET /api/settings took ~33 KB of it.
class PsramJsonAllocator : public ArduinoJson::Allocator {
 public:
  void *allocate(size_t size) override {
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
  }
  void deallocate(void *ptr) override { heap_caps_free(ptr); }
  void *reallocate(void *ptr, size_t size) override {
    return heap_caps_realloc_prefer(ptr, size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
  }
};

static void setup() {
  static PsramJsonAllocator psramJson;
  jsonalloc::set(&psramJson);  // first: the library's replay and the settings use documents
  pins::idle();
  CONSOLE.begin();
  logtee::begin();     // from here on, console and ESP-IDF log lines also go to the log ring
  settings::begin();   // NVS; modules register their settings (and commands) in their begin()
  console::begin();
  diag::begin();
  eventlog::begin();
  CONSOLE.printf("\nRetro Amiga Drive %s (Greaseweazle-compatible drive for FloppyBridge). Type 'help'.\n",
                 esp_app_get_description()->version);
  sound::begin();
  sdcard::begin();   // before media: a collection on the card can go in at power-up
  catalogue::begin();  // before media: the library's background checks recognise disks from it
  storage::begin();
  media::begin();
  drivecmds::begin();
  button::begin();
  gwdev::begin();
  statusled::begin();
  activityled::begin();  // the front panel's red drive light
  touchlogo::begin();    // the front panel's touch logo
  rfid::begin();  // the tag reader: its own task on core 1
  backup::begin();  // backup, restore, factory reset (console)
  ota::begin();     // firmware updates (console)
  unattend::begin();  // unattend.ini: its routes and console command
  net::begin();  // Wi-Fi last: the drive works without it
  api::begin();  // the web API's routes and live-state providers
  web::begin();  // the admin web page server and its WebSocket hub
  sdcard::start();  // card presence polling, once everything that listens to it is in place
  // The web UI shows every setting's label and tip, so the registry refuses one without them. A
  // refusal is a programming error: say which, then stop here, where the bench sees it at once.
  for (const std::string &r : settings::registry().rejected()) CONSOLE.printf("  ! settings: %s\n", r.c_str());
  assert(settings::registry().rejected().empty() && "a setting or settings group was refused");
  // A drive that isn't set up, with unattend.ini on its card: applies it, formats the card and
  // restarts (or, with a mistake in it, changes nothing). Every setting is registered by now.
  unattend::atBoot();
  // The collection at power-up: the first, the last used, or none (drive.startup).
  const std::string startup = libstore::startupCollection();
  if (!startup.empty()) media::insert(startup, 0, nullptr);
  drivecmds::printStatus(CONSOLE);
  ota::startSelfCheck();  // a new firmware confirms itself after 30 s, or the drive goes back
}

static void loop() {
  diag::loopPass();
  static std::string buf;
  for (int ch; (ch = CONSOLE.read()) >= 0;) {
    if (ch == '\r') continue;
    if (ch == '\n') {
      CONSOLE.printf("> %s\n", console::redacted(buf).c_str());  // passwords masked
      console::run(buf, CONSOLE);
      buf.clear();
    } else if (buf.size() < 200) {
      buf += (char)ch;
    }
  }
  diag::stepDone(diag::Step::Console);

  switch (button::poll()) {
    case diskset::Button::Event::Short:
      eventlog::post(evlog::Type::Button, 0);
      media::next();
      break;
    case diskset::Button::Event::Long:
      eventlog::post(evlog::Type::Button, 1);
      media::remove();
      break;
    case diskset::Button::Event::VeryLong:
      eventlog::post(evlog::Type::Button, 2);
      net::forceSetupAp();
      break;
    default:
      break;
  }

  diag::stepDone(diag::Step::Button);

  media::poll();
  diag::stepDone(diag::Step::Media);
  libstore::service();
  diag::stepDone(diag::Step::Library);
  rfid::service();
  diag::stepDone(diag::Step::Rfid);
  touchlogo::service();  // after rfid: a tag's lockout applies to this pass's reading
  diag::stepDone(diag::Step::Touch);
  gwdev::logHostChanges();
  diag::stepDone(diag::Step::Host);
  eventlog::service();
  diag::stepDone(diag::Step::Events);
  {
    // One reading of the drive's activity for both lights. The drive light goes off before the
    // status LED changes and on after it: the web state, served at a higher priority, can run
    // between the two (the LED's refresh waits for the RMT), and must never see "saving" with
    // the light on.
    const gw::Device::Status act = gwdev::status();
    activityled::service(act, false);
    statusled::service(act);
    diag::stepDone(diag::Step::StatusLed);
    activityled::service(act, true);
  }
  diag::stepDone(diag::Step::DriveLight);
  delay(2);
  diag::stepDone(diag::Step::Sleep);
}

// The console, the button, the touch logo, the disk changer and the LEDs run in this task on core 1 (core 0
// belongs to the Greaseweazle protocol task, which owns USB).
static void mainTask(void *) {
  setup();
  for (;;) loop();
}

extern "C" void app_main() { xTaskCreatePinnedToCore(mainTask, "main", 8192, nullptr, 1, nullptr, 1); }
