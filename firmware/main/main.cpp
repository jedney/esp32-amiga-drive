/*
  main.cpp - Retro Amiga Drive firmware: module wiring, setup/loop and the console.

  The drive is a Greaseweazle-compatible floppy controller on the native USB port, used by the
  emulators' FloppyBridge plugin (docs/DESIGN.md). Version: version.txt.

  A "disk set" is a line in /disks.txt (or the built-in list):
    insert <set>   eject any disk, insert disk 1 of the set
    BOOT button    eject, wait the gap, insert the next disk (wraps); hold 1.5 s = remove

  Build: ESP-IDF 6.1 (see README):  idf.py -p COMx build flash monitor
  Target: ESP32-S3-WROOM-1 N16R8. Console on the UART/COM port, 115200 baud.
*/
#include <dirent.h>
#include <esp_app_desc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <string>

#include "AdfDir.h"
#include "app.h"
#include "button.h"
#include "drive_log.h"
#include "gw_device.h"
#include "media.h"
#include "pins.h"
#include "status_led.h"

// ------------------------------------------------------------------ benchmark
static void benchFile(const std::string &path) {
  static uint8_t buf[4096];
  FILE *f = fopen(media::fullPath(path).c_str(), "rb");
  if (!f) { CONSOLE.println("cannot open"); return; }
  uint32_t t0 = millis(), total = 0;
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) total += n;
  fclose(f);
  uint32_t ms = std::max<uint32_t>(1, millis() - t0);
  CONSOLE.printf("file read: %lu bytes in %lu ms = %.0f KB/s\n", (unsigned long)total,
                 (unsigned long)ms, total / 1.024 / ms);
}

// ------------------------------------------------------------------ console
// Greaseweazle ack codes (usb.py), for the last flux status.
static const char *ackName(uint8_t a) {
  static const char *const N[] = {"Okay",         "BadCommand", "NoIndex",     "NoTrk0",     "FluxOverflow",
                                  "FluxUnderflow", "Wrprot",     "NoUnit",      "NoBus",      "BadUnit",
                                  "BadPin",       "BadCylinder", "OutOfSRAM", "OutOfFlash"};
  return a < sizeof N / sizeof N[0] ? N[a] : "?";
}

static void printStatus() {
  media::Status s = media::status();
  CONSOLE.printf("firmware %s   storage: flash %s   disk sets: %u from %s\n", esp_app_get_description()->version,
                 media::storageOk() ? "ok" : "FAILED", (unsigned)media::sets().sets.size(),
                 media::usingBuiltinList() ? "the built-in list" : "/disks.txt");
  if (!s.setName.empty()) {
    CONSOLE.printf("set: %s  disk %d/%d", s.setName.c_str(), s.disk + 1, s.count);
    if (s.pendingDisk >= 0) CONSOLE.printf("  (inserting %d/%d after the gap)", s.pendingDisk + 1, s.count);
    CONSOLE.println();
  } else {
    CONSOLE.println("set: none");
  }
  CONSOLE.printf("disk: %s  %s%s  write-protect=%s  disk-change=%s  unsaved sectors=%lu\n",
                 s.present ? "present" : s.loading ? "loading" : "none", s.path.c_str(),
                 s.present ? (s.hd ? " (HD)" : " (DD)") : "", s.writeProtected ? "on" : "off",
                 s.diskChange ? "set" : "clear", (unsigned long)s.unsavedSectors);
  gw::Device::Status g = gwdev::status();
  char unit[8];
  snprintf(unit, sizeof unit, "%d", g.unit);
  CONSOLE.printf("drive: selected=%s  motor=%s  cyl=%d%s  head=%d  last flux status=%s\n",
                 g.unit < 0 ? "none" : unit, g.motor ? "on" : "off", g.cyl,
                 g.initialised ? "" : " (not yet calibrated)", g.head, ackName(g.lastFluxStatus));
  CONSOLE.printf("host: %s (DTR %s)\n", gwdev::emulatorConnected() ? "emulator connected" : "no emulator",
                 gwdev::hostDtr() ? "on" : "off");
  CONSOLE.printf("usb: %s  bus=%s  sample_freq=%lu Hz\n", gwdev::usbMounted() ? "mounted" : "not mounted",
                 g.bus == gw::BUS_IBMPC ? "IBM-PC" : g.bus == gw::BUS_SHUGART ? "Shugart" : "none",
                 (unsigned long)gw::SAMPLE_FREQ);
  CONSOLE.printf("opt: gap=%lu ms  wp=%s  trace=%s  jitter=%s\n", (unsigned long)media::gapMs(),
                 media::forceWp() ? "on" : "off",
                 eventlog::trace() == eventlog::Trace::All ? "all" : eventlog::trace() == eventlog::Trace::On ? "on" : "off",
                 gwdev::jitter() ? "on" : "off");
}

// "adf": the inserted disk's volume name, free space and root directory, read from the drive's
// copy (so it includes writes not yet saved to flash). Checks what the Amiga wrote without a PC.
static bool adfRead(void *, uint32_t block, uint8_t *buf) { return media::readBlock(block, buf); }

// Amiga names are Latin-1; terminals expect UTF-8. Pads to `width` characters.
static std::string latin1ToUtf8(const std::string &s, size_t width = 0) {
  std::string o;
  size_t chars = 0;
  for (unsigned char c : s) {
    if (c < 0x80) {
      o += (char)c;
    } else {
      o += (char)(0xC0 | c >> 6);
      o += (char)(0x80 | (c & 0x3F));
    }
    chars++;
  }
  while (chars++ < width) o += ' ';
  return o;
}

static void adfInfo() {
  const media::Status s = media::status();
  const uint32_t nb = media::blocks();
  if (!nb) {
    if (s.loading) CONSOLE.println("  the disk is still loading");
    else if (s.pendingDisk >= 0) CONSOLE.printf("  no disk (disk %d/%d goes in after the gap)\n", s.pendingDisk + 1, s.count);
    else CONSOLE.println("  no disk");
    return;
  }
  const adfdir::Info i = adfdir::read(adfRead, nullptr, nb);
  CONSOLE.printf("%s (%s)\n", s.path.c_str(), s.hd ? "HD" : "DD");
  if (!i.ok) {
    if (i.dos) CONSOLE.printf("  DOS\\%u (%s): ", i.dosFlags, adfdir::dosTypeName(i.dosFlags));
    else CONSOLE.print("  ");
    CONSOLE.printf("%s\n", i.error.c_str());
    return;
  }
  CONSOLE.printf("  volume \"%s\"  DOS\\%u (%s)", latin1ToUtf8(i.volume).c_str(), i.dosFlags, adfdir::dosTypeName(i.dosFlags));
  if (i.bitmapValid) {
    CONSOLE.printf("  %lu KB free (%lu of %lu blocks)\n", (unsigned long)(i.freeBlocks / 2),
                   (unsigned long)i.freeBlocks, (unsigned long)(nb - 2));
  } else {
    CONSOLE.println("  free space unknown (bitmap not valid: the Amiga validates it at mount)");
  }
  for (const adfdir::Entry &e : i.entries) {
    char what[16];
    if (e.kind == adfdir::Entry::File) snprintf(what, sizeof what, "%lu", (unsigned long)e.size);
    else strcpy(what, e.kind == adfdir::Entry::Dir ? "(dir)" : e.kind == adfdir::Entry::Link ? "(link)" : "(?)");
    CONSOLE.printf("  %s %10s%s\n", latin1ToUtf8(e.name, 30).c_str(), what, e.badChecksum ? "  ! checksum error" : "");
  }
  CONSOLE.printf("  %u entr%s", (unsigned)i.entries.size(), i.entries.size() == 1 ? "y" : "ies");
  if (i.badBlocks) CONSOLE.printf("  ! %lu damaged block(s) or links", (unsigned long)i.badBlocks);
  if (s.unsavedSectors) CONSOLE.printf("  (includes %lu sectors not yet saved to flash)", (unsigned long)s.unsavedSectors);
  CONSOLE.println();
}

static void listSets() {
  const diskset::ParseResult &r = media::sets();
  for (const diskset::SetDef &s : r.sets) {
    CONSOLE.printf("  %-12s", s.name.c_str());
    for (size_t i = 0; i < s.disks.size(); i++)
      CONSOLE.printf("%s%s%s", i ? ", " : " ", s.disks[i].readOnly ? "!" : "", s.disks[i].path.c_str());
    CONSOLE.println();
  }
  for (const std::string &w : r.warnings) CONSOLE.printf("  ! %s\n", w.c_str());
}

static void listDir(const std::string &p) {
  const std::string dir = media::fullPath(p == "/" ? "" : p);
  DIR *d = opendir(dir.empty() ? media::mountPoint() : dir.c_str());
  if (!d) { CONSOLE.println("not a directory"); return; }
  while (struct dirent *e = readdir(d)) {
    struct stat st = {};
    stat((media::fullPath(p == "/" ? "" : p) + "/" + e->d_name).c_str(), &st);
    const bool isDir = S_ISDIR(st.st_mode);
    CONSOLE.printf("  %s%s  %lu\n", e->d_name, isDir ? "/" : "", (unsigned long)(isDir ? 0 : st.st_size));
  }
  closedir(d);
}

static void help() {
  CONSOLE.println(
      "insert <set>       eject any disk, insert disk 1 of the set\n"
      "next               same as pressing BOOT: next disk of the set, after the eject gap\n"
      "remove             eject; the drive stays empty (same as holding BOOT 1.5 s)\n"
      "status             set, disk k/N, cylinder, head, motor, selected unit, disk change, write protect, ...\n"
      "disks | reload     list the disk sets | re-read /disks.txt\n"
      "adf                volume name, free space and root directory of the inserted disk\n"
      "ls [dir]           list files in storage\n"
      "stats              event-log counters: steps, direction changes, motor run time, ...\n"
      "usb                USB link, protocol and controller state (diagnostics)\n"
      "opt gap <ms>       time the drive stays empty between disks (default 1500)\n"
      "opt wp on|off      force every disk write-protected\n"
      "opt trace on|off|all  drive operations as [evt] lines (all: include the host's idle polling)\n"
      "opt jitter on|off  move each read transition by up to +-1 tick (42 ns), like a real drive\n"
      "newdisk <path>     create an empty 880 KB image file (e.g. to 'gw write' an ADF onto)\n"
      "sync               save written sectors to the image file now (normally 1.5 s after the last write)\n"
      "seed [force]       create (or restore) /images/test_a.adf and test_b.adf\n"
      "bench file <path>  read speed of a file in storage");
}

static void handle(std::string line) {
  line = trimmed(line);
  if (line.empty()) return;
  std::string rest;  // everything after the first word: set names may contain spaces
  {
    const size_t sp = line.find(' ');
    rest = sp == std::string::npos ? "" : trimmed(line.substr(sp + 1));
  }
  std::string a[4];
  int n = 0;
  while (!line.empty() && n < 4) {
    const size_t sp = line.find(' ');
    a[n++] = sp == std::string::npos ? line : line.substr(0, sp);
    line = sp == std::string::npos ? "" : trimmed(line.substr(sp + 1));
  }
  const std::string &c = a[0];

  if (c == "help" || c == "?") help();
  else if (c == "status") printStatus();
  else if (c == "stats") eventlog::printStats();
  else if (c == "usb") gwdev::printUsb();
  else if (c == "disks") listSets();
  else if (c == "reload") media::reload();
  else if (c == "ls") listDir(n > 1 ? a[1] : "/");
  else if (c == "insert" && n > 1) media::insert(rest.c_str());
  else if (c == "remove") media::remove();
  else if (c == "next") media::next();
  else if (c == "opt" && n > 2 && a[1] == "gap") {
    media::setGapMs((uint32_t)atoi(a[2].c_str()));
    // FloppyBridge looks for a removed disk every 500 ms; a shorter empty spell can go unseen.
    if (media::gapMs() < 1000) CONSOLE.println("  ! gaps under ~1000 ms can be missed by FloppyBridge (it polls every 500 ms)");
    printStatus();
  }
  else if (c == "opt" && n > 2 && a[1] == "wp") { media::setForceWp(a[2] == "on"); printStatus(); }
  else if (c == "opt" && n > 2 && a[1] == "jitter") { gwdev::setJitter(a[2] == "on"); printStatus(); }
  else if (c == "adf") adfInfo();
  else if (c == "opt" && n > 2 && a[1] == "trace") {
    eventlog::setTrace(a[2] == "all" ? eventlog::Trace::All : a[2] == "on" ? eventlog::Trace::On : eventlog::Trace::Off);
    printStatus();
  }
  else if (c == "seed") {
    media::flushNow(30000);  // an ejected image may still be saving
    CONSOLE.println(media::seed(a[1] == "force") ? "ok" : "failed");
  }
  else if (c == "newdisk" && n > 1) media::newDisk(a[1].c_str());
  else if (c == "sync") CONSOLE.println(media::flushNow(30000) ? "saved" : "still saving (see 'status')");
  else if (c == "bench" && a[1] == "file" && n > 2) benchFile(a[2]);
  else CONSOLE.println("? (type help)");
}

// ------------------------------------------------------------------ setup / loop
static void setup() {
  pins::idle();
  CONSOLE.begin();
  eventlog::begin();
  CONSOLE.printf("\nRetro Amiga Drive %s (Greaseweazle-compatible drive for FloppyBridge). Type 'help'.\n",
                 esp_app_get_description()->version);
  media::begin();
  button::begin();
  gwdev::begin();
  statusled::begin();
  // The first set is in the drive at power-up.
  if (!media::sets().sets.empty()) media::insert(media::sets().sets[0].name.c_str());
  printStatus();
}

static void loop() {
  static std::string buf;
  for (int ch; (ch = CONSOLE.read()) >= 0;) {
    if (ch == '\r') continue;
    if (ch == '\n') {
      CONSOLE.printf("> %s\n", buf.c_str());
      handle(buf);
      buf.clear();
    } else if (buf.size() < 200) {
      buf += (char)ch;
    }
  }

  switch (button::poll()) {
    case diskset::Button::Event::Short:
      eventlog::post(evlog::Type::Button, 0);
      media::next();
      break;
    case diskset::Button::Event::Long:
      eventlog::post(evlog::Type::Button, 1);
      media::remove();
      break;
    default:
      break;
  }

  media::poll();
  eventlog::service();
  statusled::service();
  delay(2);
}

// The console, the button, the disk changer and the LED run in this task on core 1 (core 0
// belongs to the Greaseweazle protocol task, which owns USB).
static void mainTask(void *) {
  setup();
  for (;;) loop();
}

extern "C" void app_main() { xTaskCreatePinnedToCore(mainTask, "main", 8192, nullptr, 1, nullptr, 1); }
