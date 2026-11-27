// api_drive.cpp - the drive (DF0) API: insert, next, eject, sync, the disk's directory, the
// event counters and the disk sets; state providers drive and tracks; toasts for disk changes.
// See docs/web-api.md.
#include <string.h>

#include "AdfDir.h"
#include "api.h"
#include "app.h"
#include "drive_log.h"
#include "gw_device.h"
#include "media.h"
#include "status_led.h"
#include "web.h"
#include "web_ws.h"
#include "webui.h"

namespace api {

namespace {

bool readBlock(void *, uint32_t block, uint8_t *buf) { return media::readBlock(block, buf); }

// The inserted disk's volume name (UTF-8), "" for none or a disk without AmigaDOS. One 512-byte
// copy from the RAM image per call: cheap enough for the 250 ms state check, and it follows the
// Amiga's writes (a relabel) at once.
std::string volume() {
  const uint32_t nb = media::blocks();
  std::string n;
  if (!nb || !adfdir::volumeName(readBlock, nullptr, nb, n)) return "";
  return adfdir::latin1ToUtf8(n);
}

const char *busName(gw::Bus b) { return b == gw::BUS_IBMPC ? "ibmpc" : b == gw::BUS_SHUGART ? "shugart" : "none"; }

void driveState(JsonObject o) {
  const media::Status m = media::status();
  o["set"] = m.setName;
  o["setId"] = m.setId;              // the collection id; "quick" for a quick insert
  o["quick"] = m.setId == "quick";
  o["disk"] = m.disk + 1;  // 1-based; 0 = none
  o["pending"] = m.pendingDisk + 1;
  o["gapMs"] = m.gapRemainingMs;
  o["count"] = m.count;
  o["present"] = m.present;
  o["loading"] = m.loading;
  o["writeProtected"] = m.writeProtected;
  o["hd"] = m.hd;
  o["diskChange"] = m.diskChange;
  o["unsavedSectors"] = m.unsavedSectors;
  o["path"] = m.path;
  o["volume"] = volume();
  JsonArray disks = o["disks"].to<JsonArray>();
  for (const std::string &p : m.disks) disks.add(p);
  const gw::Device::Status g = gwdev::status();
  o["motor"] = g.motor;
  o["cyl"] = g.cyl;
  o["side"] = g.head;
  o["unit"] = g.unit;
  o["bus"] = busName(g.bus);
  o["reading"] = g.reading;
  o["writing"] = g.writing;
  JsonObject u = o["usb"].to<JsonObject>();
  u["mounted"] = gwdev::usbMounted();
  u["dtr"] = gwdev::hostDtr();
  u["emulator"] = gwdev::emulatorConnected();
  o["led"] = statusled::colourName();
}

// Seconds since each track was last read / written (60 = a minute or more, or never).
void tracksState(JsonObject o) {
  uint8_t r[eventlog::MAP_TRACKS], w[eventlog::MAP_TRACKS];
  eventlog::trackAges(r, w, 60);
  JsonArray ra = o["read"].to<JsonArray>(), wa = o["write"].to<JsonArray>();
  for (int i = 0; i < eventlog::MAP_TRACKS; i++) {
    ra.add(r[i]);
    wa.add(w[i]);
  }
}

esp_err_t driveReply(web::Req &q, const char *message) {
  JsonDocument d;
  d["ok"] = true;
  d["message"] = message;
  return q.json(200, d);
}

esp_err_t postInsert(web::Req &q) {
  JsonDocument in;
  if (!q.jsonBody(in)) return ESP_OK;
  const std::string set = in["set"] | "";
  const int disk = in["disk"] | 0;
  if (set.empty()) return q.error(400, "invalid", "Choose a collection to put in the drive.");
  std::string err;
  if (!media::insert(set, disk, &err)) return q.error(400, "invalid", err);
  return driveReply(q, "Changing disks.");
}

esp_err_t postNext(web::Req &q) {
  std::string err;
  if (!media::next(&err)) return q.error(409, "no_set", err);
  return driveReply(q, "Changing to the next disk.");
}

esp_err_t postEject(web::Req &q) {
  media::remove();
  return driveReply(q, "The drive is empty.");
}

// ASYNC: saving may take seconds.
esp_err_t postSync(web::Req &q) {
  const bool saved = media::flushNow(30000);
  JsonDocument d;
  d["saved"] = saved;
  d["message"] = saved ? "All changes are saved." : "The drive is still saving. Try again in a moment.";
  return q.json(200, d);
}

const char *kindName(adfdir::Entry::Kind k) {
  switch (k) {
    case adfdir::Entry::File: return "file";
    case adfdir::Entry::Dir: return "dir";
    case adfdir::Entry::Link: return "link";
    default: return "other";
  }
}

// The disk's root directory from its RAM copy (so it includes unsaved writes). A few hundred
// 512-byte copies at most, each under the media lock on its own: no file I/O.
esp_err_t getDir(web::Req &q) {
  const media::Status s = media::status();
  JsonDocument d;
  d["present"] = s.present;
  d["loading"] = s.loading;
  d["path"] = s.path;
  d["hd"] = s.hd;
  d["unsaved"] = s.unsavedSectors;
  const uint32_t nb = media::blocks();
  if (!nb) return q.json(200, d);
  const adfdir::Info i = adfdir::read(readBlock, nullptr, nb);
  d["dos"] = i.dos ? adfdir::dosTypeName(i.dosFlags) : "";
  d["ok"] = i.ok;
  if (!i.ok) d["error"] = i.error;
  d["volume"] = adfdir::latin1ToUtf8(i.volume);
  d["totalBlocks"] = nb;
  d["bitmapValid"] = i.bitmapValid;
  d["freeBlocks"] = i.freeBlocks;
  d["badBlocks"] = i.badBlocks;
  JsonArray arr = d["entries"].to<JsonArray>();
  for (const adfdir::Entry &e : i.entries) {
    JsonObject o = arr.add<JsonObject>();
    o["name"] = adfdir::latin1ToUtf8(e.name);
    o["kind"] = kindName(e.kind);
    o["size"] = e.size;
    o["bad"] = e.badChecksum;
  }
  return q.json(200, d);
}

esp_err_t getStats(web::Req &q) {
  const evlog::Stats s = eventlog::stats();
  JsonDocument d;
  d["events"] = s.events;
  d["ejects"] = s.ejects;
  d["inserts"] = s.inserts;
  d["buttonPresses"] = s.buttonPresses;
  d["dskchgSets"] = s.dskchgSets;
  d["dskchgClears"] = s.dskchgClears;
  d["cylinder"] = s.cylinder;
  d["head"] = s.head;
  d["seeks"] = s.seeks;
  d["steps"] = s.steps;
  d["stepsIn"] = s.stepsIn;
  d["stepsOut"] = s.stepsOut;
  d["directionChanges"] = s.directionChanges;
  d["stepsPerSecond"] = s.stepsPerSecond();
  d["seekTimeMs"] = (uint32_t)(s.seekTimeUs / 1000);
  d["noClickSteps"] = s.noClickSteps;
  d["motorOn"] = s.motorOn;
  d["motorStarts"] = s.motorStarts;
  d["motorRunS"] = (uint32_t)(s.motorRunMs(millis()) / 1000);
  d["reads"] = s.reads;
  d["readKB"] = (uint32_t)(s.readBytes / 1024);
  d["readTimeMs"] = (uint32_t)(s.readTimeUs / 1000);
  d["writes"] = s.writes;
  d["sectorsWritten"] = s.sectorsWritten;
  d["erases"] = s.erases;
  d["resets"] = s.resets;
  d["commsResets"] = s.commsResets;
  d["watchdogs"] = s.watchdogs;
  d["abandoned"] = s.abandoned;
  d["loads"] = s.loads;
  d["loadMsMax"] = s.loadMsMax;
  d["flushes"] = s.flushes;
  d["flushedSectors"] = s.flushedSectors;
  d["flushMsMax"] = s.flushMsMax;
  d["flushMsTotal"] = (uint32_t)s.flushMsTotal;
  d["flushFailures"] = s.flushFailures;
  return q.json(200, d);
}

esp_err_t getSets(web::Req &q) {
  const diskset::ParseResult r = media::setsCopy();
  const media::Status s = media::status();
  JsonDocument d;
  d["source"] = "library";
  d["current"] = s.setName;
  JsonArray sets = d["sets"].to<JsonArray>();
  for (const diskset::SetDef &set : r.sets) {
    JsonObject o = sets.add<JsonObject>();
    o["name"] = set.name;
    o["id"] = set.id;
    o["blocked"] = set.blocked;
    JsonArray disks = o["disks"].to<JsonArray>();
    for (const diskset::DiskRef &ref : set.disks) {
      JsonObject k = disks.add<JsonObject>();
      k["path"] = ref.path;
      k["readOnly"] = ref.readOnly || diskset::isProgramImage(ref.path);
    }
  }
  JsonArray w = d["warnings"].to<JsonArray>();
  for (const std::string &x : r.warnings) w.add(x);
  return q.json(200, d);
}

// ------------------------------------------------------------------ toasts (loop task)
std::string fileName(const char *path) {
  const char *p = path ? path : "";
  const char *s = strrchr(p, '/');
  if (!s) s = strrchr(p, ':');
  return s ? s + 1 : p;
}

void onDriveEvent(const evlog::Event &e) {
  using T = evlog::Type;
  char b[128];
  switch (e.type) {
    case T::Insert:
      if (e.c) {
        snprintf(b, sizeof b, "Disk %d of %s couldn't be read, so the drive is empty.", (int)e.a + 1, e.name);
        webws::toast("error", b);
      } else if (e.b > 1) {
        snprintf(b, sizeof b, "Disk %d of %d of %s is in.", (int)e.a + 1, (int)e.b, e.name);
        webws::toast("info", b);
      } else {
        snprintf(b, sizeof b, "%s is in.", e.name);
        webws::toast("info", b);
      }
      break;
    case T::Eject:
      // An eject on the way to another disk is announced by that disk's insert.
      if (media::status().pendingDisk < 0) webws::toast("info", "Disk ejected.");
      break;
    case T::Flush:
      if (e.c) {
        snprintf(b, sizeof b, "The drive couldn't save the Amiga's changes to %s.", fileName(e.detail).c_str());
        webws::toast("error", b);
      } else if (e.b > 1000) {
        webws::toast("info", "Changes saved.");
      }
      break;
    default:
      break;
  }
}

}  // namespace

void beginDrive() {
  web::on(HTTP_POST, "/api/drive/insert", postInsert);
  web::on(HTTP_POST, "/api/drive/next", postNext);
  web::on(HTTP_POST, "/api/drive/eject", postEject);
  web::on(HTTP_POST, "/api/drive/sync", postSync, web::ASYNC);
  web::on(HTTP_GET, "/api/drive/dir", getDir);
  web::on(HTTP_GET, "/api/drive/stats", getStats);
  web::on(HTTP_GET, "/api/sets", getSets);
  state::provide("drive", driveState);
  state::provide("tracks", tracksState, 1000);
  eventlog::addListener(onDriveEvent);
  webui::addPage({"drive", "DF0:", "See what's in the drive right now, change disks, or eject.", "drive",
                  "pages/drive.js", 10, nullptr});
}

}  // namespace api
