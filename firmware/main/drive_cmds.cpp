// drive_cmds.cpp - see drive_cmds.h.
#include "drive_cmds.h"

#include <dirent.h>
#include <esp_app_desc.h>
#include <esp_attr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <memory>
#include <string>

#include "AdfDir.h"
#include "console.h"
#include "drive_log.h"
#include "gw_device.h"
#include "library_store.h"
#include "media.h"
#include "net.h"
#include "sdcard.h"
#include "settings_nvs.h"

namespace drivecmds {

using console::Args;
using console::Out;

namespace {

// Greaseweazle ack codes (usb.py), for the last flux status.
const char *ackName(uint8_t a) {
  static const char *const N[] = {"Okay",         "BadCommand", "NoIndex",     "NoTrk0",     "FluxOverflow",
                                  "FluxUnderflow", "Wrprot",     "NoUnit",      "NoBus",      "BadUnit",
                                  "BadPin",       "BadCylinder", "OutOfSRAM", "OutOfFlash"};
  return a < sizeof N / sizeof N[0] ? N[a] : "?";
}

// ------------------------------------------------------------------ adf
// "adf": the inserted disk's volume name, free space and root directory, read from the drive's
// copy (so it includes writes not yet saved to flash). Checks what the Amiga wrote without a PC.
bool adfRead(void *, uint32_t block, uint8_t *buf) { return media::readBlock(block, buf); }

// Amiga names are Latin-1; terminals expect UTF-8. Pads to `width` characters.
std::string latin1ToUtf8(const std::string &s, size_t width = 0) {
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

bool cmdAdf(const Args &, Out &out) {
  const media::Status s = media::status();
  const uint32_t nb = media::blocks();
  if (!nb) {
    if (s.loading) out.println("  the disk is still loading");
    else if (s.pendingDisk >= 0) out.printf("  no disk (disk %d/%d goes in after the gap)\n", s.pendingDisk + 1, s.count);
    else out.println("  no disk");
    return true;
  }
  const adfdir::Info i = adfdir::read(adfRead, nullptr, nb);
  out.printf("%s (%s)\n", s.path.c_str(), s.hd ? "HD" : "DD");
  if (!i.ok) {
    if (i.dos) out.printf("  DOS\\%u (%s): ", i.dosFlags, adfdir::dosTypeName(i.dosFlags));
    else out.print("  ");
    out.printf("%s\n", i.error.c_str());
    return true;
  }
  out.printf("  volume \"%s\"  DOS\\%u (%s)", latin1ToUtf8(i.volume).c_str(), i.dosFlags, adfdir::dosTypeName(i.dosFlags));
  if (i.bitmapValid) {
    out.printf("  %lu KB free (%lu of %lu blocks)\n", (unsigned long)(i.freeBlocks / 2),
               (unsigned long)i.freeBlocks, (unsigned long)(nb - 2));
  } else {
    out.println("  free space unknown (bitmap not valid: the Amiga validates it at mount)");
  }
  for (const adfdir::Entry &e : i.entries) {
    char what[16];
    if (e.kind == adfdir::Entry::File) snprintf(what, sizeof what, "%lu", (unsigned long)e.size);
    else strcpy(what, e.kind == adfdir::Entry::Dir ? "(dir)" : e.kind == adfdir::Entry::Link ? "(link)" : "(?)");
    out.printf("  %s %10s%s\n", latin1ToUtf8(e.name, 30).c_str(), what, e.badChecksum ? "  ! checksum error" : "");
  }
  out.printf("  %u entr%s", (unsigned)i.entries.size(), i.entries.size() == 1 ? "y" : "ies");
  if (i.badBlocks) out.printf("  ! %lu damaged block(s) or links", (unsigned long)i.badBlocks);
  if (s.unsavedSectors) out.printf("  (includes %lu sectors not yet saved to flash)", (unsigned long)s.unsavedSectors);
  out.println();
  return true;
}

// ------------------------------------------------------------------ disk sets and the changer
bool cmdDisks(const Args &, Out &out) {
  const diskset::ParseResult r = media::setsCopy();
  for (const diskset::SetDef &s : r.sets) {
    out.printf("  %-12s %-5s", s.name.c_str(), s.id.c_str());
    for (size_t i = 0; i < s.disks.size(); i++)
      out.printf("%s%s%s", i ? ", " : " ", s.disks[i].readOnly ? "!" : "", s.disks[i].path.c_str());
    out.println();
  }
  for (const std::string &w : r.warnings) out.printf("  ! %s\n", w.c_str());
  return true;
}

bool cmdStatus(const Args &, Out &out) {
  printStatus(out);
  return true;
}
bool cmdReload(const Args &, Out &) {
  libstore::reload();
  return true;
}
bool cmdInsert(const Args &a, Out &) {
  if (a.size() < 2) return false;
  media::insert(a.rest.c_str());
  return true;
}
bool cmdRemove(const Args &, Out &) {
  media::remove();
  return true;
}
bool cmdNext(const Args &, Out &) {
  media::next();
  return true;
}

// "opt": the console's short forms of the drive settings (set drive.gapMs ..., etc.).
bool cmdOpt(const Args &a, Out &out) {
  static const struct {
    const char *opt, *key;
  } MAP[] = {{"gap", "drive.gapMs"}, {"wp", "drive.forceWp"}, {"trace", "log.trace"}, {"jitter", "drive.jitter"}};
  if (a.size() < 3) return false;
  for (const auto &m : MAP) {
    if (a[1] != m.opt) continue;
    std::string err;
    if (!settings::registry().set(m.key, a[2], &err)) out.printf("  ! %s\n", err.c_str());
    printStatus(out);
    return true;
  }
  return false;
}

// ------------------------------------------------------------------ storage
bool cmdLs(const Args &a, Out &out) {
  std::string p = a.size() > 1 ? a[1] : "/";
  if (p == "sd:") p = "sd:/";
  const bool sd = startsWith(p, "sd:/");
  std::unique_ptr<sdcard::Busy> busy;
  if (sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) {
      out.printf("%s\n", sdcard::notIn());
      return true;
    }
  }
  std::string dir = sd ? media::fullPath(p) : media::fullPath(p == "/" ? "" : p);
  if (dir.size() > 1 && dir.back() == '/') dir.pop_back();
  DIR *d = opendir(dir.c_str());
  if (!d) {
    out.println("not a directory");
    return true;
  }
  while (struct dirent *e = readdir(d)) {
    struct stat st = {};
    stat((dir + "/" + e->d_name).c_str(), &st);
    const bool isDir = S_ISDIR(st.st_mode);
    out.printf("  %s%s  %lu\n", e->d_name, isDir ? "/" : "", (unsigned long)(isDir ? 0 : st.st_size));
  }
  closedir(d);
  return true;
}

bool cmdNewdisk(const Args &a, Out &) {
  if (a.size() < 2) return false;
  if (media::newDisk(a[1].c_str())) libstore::addFile(a[1]);
  return true;
}

bool cmdSync(const Args &, Out &out) {
  out.println(media::flushNow(30000) ? "saved" : "still saving (see 'status')");
  return true;
}

bool cmdSeed(const Args &a, Out &out) {
  media::flushNow(30000);  // an ejected image may still be saving
  const std::vector<std::string> paths = libstore::seedTargets(media::seedPaths());  // where they are now
  const bool ok = media::seed(a[1] == "force", true, &paths);
  libstore::filesChanged(paths);  // their records: checks made again, missing cleared
  out.println(ok ? "ok" : "failed");
  return true;
}

bool cmdBench(const Args &a, Out &out) {
  if (a[1] != "file" || a.size() < 3) return false;
  EXT_RAM_BSS_ATTR static uint8_t buf[4096];
  FILE *f = fopen(media::fullPath(a[2]).c_str(), "rb");
  if (!f) {
    out.println("cannot open");
    return true;
  }
  uint32_t t0 = millis(), total = 0;
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) total += n;
  fclose(f);
  uint32_t ms = std::max<uint32_t>(1, millis() - t0);
  out.printf("file read: %lu bytes in %lu ms = %.0f KB/s\n", (unsigned long)total, (unsigned long)ms,
             total / 1.024 / ms);
  return true;
}

}  // namespace

void printStatus(Out &out) {
  media::Status s = media::status();
  const libstore::Counts c = libstore::counts();
  const sdcard::Info sd = sdcard::info();
  char sdText[48];
  if (sd.mounted) snprintf(sdText, sizeof sdText, "%.1f GB free", sd.freeB / 1e9);
  else snprintf(sdText, sizeof sdText, "%s", sd.ejected ? "safely removed" : sd.present ? "not usable" : "none");
  out.printf("firmware %s   storage: flash %s, SD card %s   library: %lu collections, %lu disks\n",
             esp_app_get_description()->version, media::storageOk() ? "ok" : "FAILED", sdText,
             (unsigned long)c.collections, (unsigned long)c.disks);
  if (s.orphanSectors)
    out.printf("  ! %lu changed sectors are waiting for an SD card that was taken out (Storage page, or `sd`)\n",
               (unsigned long)s.orphanSectors);
  if (!s.setName.empty()) {
    out.printf("set: %s  disk %d/%d", s.setName.c_str(), s.disk + 1, s.count);
    if (s.pendingDisk >= 0)
      out.printf("  (inserting %d/%d in %lu ms)", s.pendingDisk + 1, s.count, (unsigned long)s.gapRemainingMs);
    out.println();
  } else {
    out.println("set: none");
  }
  std::string vol;
  if (s.present) {
    const uint32_t nb = media::blocks();
    if (nb && adfdir::volumeName(adfRead, nullptr, nb, vol)) vol = "  volume \"" + adfdir::latin1ToUtf8(vol) + "\"";
    else vol.clear();
  }
  out.printf("disk: %s  %s%s%s  write-protect=%s  disk-change=%s  unsaved sectors=%lu\n",
             s.present ? "present" : s.loading ? "loading" : "none", s.path.c_str(),
             s.present ? (s.hd ? " (HD)" : " (DD)") : "", vol.c_str(), s.writeProtected ? "on" : "off",
             s.diskChange ? "set" : "clear", (unsigned long)s.unsavedSectors);
  gw::Device::Status g = gwdev::status();
  char unit[8];
  snprintf(unit, sizeof unit, "%d", g.unit);
  out.printf("drive: selected=%s  motor=%s  cyl=%d%s  head=%d  last flux status=%s\n",
             g.unit < 0 ? "none" : unit, g.motor ? "on" : "off", g.cyl,
             g.initialised ? "" : " (not yet calibrated)", g.head, ackName(g.lastFluxStatus));
  out.printf("host: %s (DTR %s)\n", gwdev::emulatorConnected() ? "emulator connected" : "no emulator",
             gwdev::hostDtr() ? "on" : "off");
  out.printf("usb: %s  bus=%s  sample_freq=%lu Hz\n", gwdev::usbMounted() ? "mounted" : "not mounted",
             g.bus == gw::BUS_IBMPC ? "IBM-PC" : g.bus == gw::BUS_SHUGART ? "Shugart" : "none",
             (unsigned long)gw::SAMPLE_FREQ);
  out.printf("opt: gap=%lu ms  wp=%s  trace=%s  jitter=%s\n", (unsigned long)media::gapMs(),
             media::forceWp() ? "on" : "off",
             eventlog::trace() == eventlog::Trace::All ? "all" : eventlog::trace() == eventlog::Trace::On ? "on" : "off",
             gwdev::jitter() ? "on" : "off");
  out.printf("%s\n%s\n", net::statusLine().c_str(), net::clockLine().c_str());
}

void begin() {
  using namespace console;
  add({"insert", "<set> [disk]", "eject any disk, insert disk 1 (or the disk given) of the set",
       "Put a collection's first disk (or the disk you name) in the drive.",
       "drive", 0, cmdInsert});
  add({"next", "", "same as pressing BOOT: next disk of the set, after the eject gap",
       "Change to the next disk of the collection, like pressing the button.", "drive", 0, cmdNext});
  add({"remove", "", "eject; the drive stays empty (same as holding BOOT 1.5 s)", "Eject the disk and leave the drive empty.",
       "drive", 0, cmdRemove});
  add({"status", "", "set, disk k/N, cylinder, head, motor, selected unit, disk change, write protect, ...",
       "What the drive is doing right now.", "drive", WEB, cmdStatus});
  add({"disks", "", "list the collections (disk sets): name, id, disks", "List the collections the drive knows.", "drive", 0, cmdDisks});
  add({"reload", "", "re-read the library from its journal (/db/library.jsonl)", "Read the library of disks and collections again from storage.", "drive", WEB, cmdReload});
  add({"adf", "", "volume name, free space and root directory of the inserted disk",
       "Show the name, free space and files of the disk in the drive.", "drive", WEB, cmdAdf});
  add({"opt", "gap|wp|trace|jitter <value>", "short forms of set drive.gapMs, drive.forceWp, log.trace, drive.jitter",
       "Change a drive option.", "drive", 0, cmdOpt});
  add({"ls", "[dir]", "list files in storage (sd:/... for the SD card)", "List the files stored on the drive.", "storage", 0, cmdLs});
  add({"newdisk", "<path>", "create an empty 880 KB image file (/images/x.adf or sd:/amiga/images/x.adf) and add it to the library (e.g. to 'gw write' an ADF onto)",
       "Create an empty disk image file.", "storage", 0, cmdNewdisk});
  add({"sync", "", "save written sectors to the image file now (normally 1.5 s after the last write)",
       "Save the Amiga's changes to storage now.", "storage", WEB | SLOW, cmdSync});
  add({"seed", "[force]", "create (or restore) the writable test disks test_a.adf and test_b.adf",
       "Create the two writable test disks, or put them back as new.", "storage", WEB | DANGER | SLOW, cmdSeed});
  add({"bench", "file <path>", "read speed of a file in storage", "Measure how fast a stored file can be read.",
       "diagnostics", SLOW, cmdBench});
}

}  // namespace drivecmds
