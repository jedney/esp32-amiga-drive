// api_maint.cpp - the Maintenance page's API (docs/web-api.md §12): backups (download, to the SD
// card, list, delete), restores (upload or from the card), the factory reset, and firmware
// updates (OTA). The work is in main/backup.* and main/ota.*; every route that reads or writes
// files is ASYNC.
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "api.h"
#include "app.h"
#include "backup.h"
#include "gw_device.h"
#include "library_store.h"
#include "media.h"
#include "ota.h"
#include "sdcard.h"
#include "storage.h"
#include "web.h"
#include "web_ws.h"
#include "webui.h"

namespace api {

namespace {

using std::string;

constexpr size_t DRAIN_LIMIT = 2 * 1024 * 1024;

const char *const STILL_SAVING = "The drive is still saving the Amiga's changes; try again in a few seconds.";
const char *const ORPHANS =
    "Changes to a disk are waiting for its SD card, and the restart afterwards would lose them. Put the card back, or "
    "save or discard them on the Storage page first.";

// Reads and drops the rest of a body the route refuses (`left` bytes of it still to come; all of
// it by default), so the browser gets the answer. False when it's too big to wait for: the
// connection is closed instead.
bool drain(web::Req &q, size_t left = SIZE_MAX) {
  if (left == SIZE_MAX) left = q.contentLength();
  if (left > DRAIN_LIMIT) return false;
  char buf[1024];
  int stalls = 0;
  while (left) {
    const int k = httpd_req_recv(q.raw(), buf, left < sizeof buf ? left : sizeof buf);
    if (k == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 3) continue;
    if (k <= 0) return false;
    stalls = 0;
    left -= (size_t)k;
  }
  return true;
}

esp_err_t refuse(web::Req &q, int status, const char *code, const string &msg, const JsonDocument *detail = nullptr,
                 size_t left = SIZE_MAX) {
  const bool drained = drain(q, left);
  q.error(status, code, msg, detail);
  return drained ? ESP_OK : ESP_FAIL;
}

// Reads up to len bytes of the body (of `left` still to come): the count, 0 at the end, -1 if the
// sender stopped (three 10 s timeouts in a row).
int recvSome(web::Req &q, size_t &left, uint8_t *buf, size_t len) {
  if (!left) return 0;
  int stalls = 0;
  for (;;) {
    const int k = httpd_req_recv(q.raw(), (char *)buf, len < left ? len : left);
    if (k == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 3) continue;
    if (k <= 0) return -1;
    left -= (size_t)k;
    return k;
  }
}

void broadcastJob(const char *kind, const string &state, const string &name, const string &msg, uint64_t done,
                  uint64_t total) {
  static std::atomic<uint32_t> ids{1};
  static uint32_t id = 0;
  if (state == "running" && done == 0) id = ids++;
  JsonDoc d;
  d["t"] = "job";
  d["id"] = id;
  d["kind"] = kind;
  d["state"] = state;
  d["name"] = name;
  d["msg"] = msg;
  d["done"] = done;
  d["total"] = total;
  d["pct"] = total ? (int)(done * 100 / total) : 0;
  string s;
  serializeJson(d, s);
  webws::broadcast("job", s);
}

int64_t nowParam(const webutil::Query &qs) {
  long long ms = 0;
  return qs.getInt("now", &ms) && ms > 0 ? (int64_t)(ms / 1000) : 0;
}

// ------------------------------------------------------------------ backups
esp_err_t getBackup(web::Req &q) {
  uint32_t parts;
  string err;
  if (!backup::parseParts(q.query().get("parts"), &parts, &err)) return q.error(400, "invalid", err);
  if (!media::flushNow(30000)) return q.error(409, "unsaved", STILL_SAVING);
  const string name = backup::fileName(nowParam(q.query()));
  q.setHeader("Content-Disposition", "attachment; filename=\"" + name + "\"");
  q.setHeader("Cache-Control", "no-store");
  q.setHeader("X-ARD-Parts", backup::partsCsv(parts));
  esp_err_t e = q.begin(200, "application/x-tar");
  if (e != ESP_OK) return e;
  const string why = backup::write(parts, nowParam(q.query()), [&](const uint8_t *p, size_t n) {
    return q.chunk((const char *)p, n) == ESP_OK;
  });
  if (!why.empty()) {
    CONSOLE.printf("  ! backup download: %s\n", why.c_str());
    return ESP_FAIL;  // the browser sees a failed download (the reply had already started)
  }
  return q.end();
}

void estimateJson(JsonObject o, const backup::Estimate &e) {
  JsonObject b = o["bytes"].to<JsonObject>();
  b["settings"] = e.settings;
  b["secrets"] = 0;
  b["library"] = e.library;
  b["labels"] = e.labels;
  b["images-internal"] = e.imagesInternal;
  b["images-sd"] = e.imagesSd;
  JsonObject f = o["files"].to<JsonObject>();
  f["labels"] = e.labelFiles;
  f["images-internal"] = e.imageFilesInternal;
  f["images-sd"] = e.imageFilesSd;
  o["sdIn"] = e.sdIn;
}

esp_err_t getEstimate(web::Req &q) {
  uint32_t parts = backup::DEFAULT_PARTS;
  string err;
  if (q.query().has("parts") && !backup::parseParts(q.query().get("parts"), &parts, &err))
    return q.error(400, "invalid", err);
  const backup::Estimate e = backup::estimate();
  JsonDoc d;
  estimateJson(d.to<JsonObject>(), e);
  d["parts"] = backup::partsCsv(parts);
  d["total"] = e.total(parts);
  return q.json(200, d);
}

esp_err_t postToSd(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  uint32_t parts;
  string err;
  if (!backup::parseParts(in["parts"] | "", &parts, &err)) return q.error(400, "invalid", err);
  const int64_t now = (int64_t)((in["now"] | 0.0) / 1000);
  const uint32_t id = backup::startToSd(parts, now, &err);
  if (!id) return q.error(409, "refused", err);
  const backup::Job j = backup::job();
  JsonDoc d;
  d["id"] = id;
  d["name"] = j.name;
  d["message"] = j.message;
  return q.json(202, d);
}

void jobJson(JsonObject o, const backup::Job &j) {
  o["id"] = j.id;
  o["kind"] = j.kind;
  o["state"] = j.state;
  o["name"] = j.name;
  o["message"] = j.message;
  o["done"] = j.done;
  o["total"] = j.total;
}

esp_err_t getJob(web::Req &q) {
  JsonDoc d;
  jobJson(d.to<JsonObject>(), backup::job());
  return q.json(200, d);
}

esp_err_t postCancel(web::Req &q) {
  backup::cancelJob();
  JsonDoc d;
  jobJson(d.to<JsonObject>(), backup::job());
  return q.json(200, d);
}

esp_err_t getList(web::Req &q) {
  std::vector<backup::SdBackup> list;
  string err;
  JsonDoc d;
  const bool ok = backup::listSd(&list, &err);
  d["sd"] = ok;
  if (!ok) d["message"] = err;
  JsonArray a = d["backups"].to<JsonArray>();
  for (const backup::SdBackup &b : list) {
    JsonObject o = a.add<JsonObject>();
    o["name"] = b.name;
    o["bytes"] = b.bytes;
    JsonDoc m;
    if (!b.manifest.empty() && !deserializeJson(m, b.manifest)) o["manifest"] = m;
    else o["manifest"] = nullptr;
  }
  return q.json(200, d);
}

esp_err_t getSdBackup(web::Req &q) {
  const string name = q.param(0);
  const string bad = backup::checkName(name);
  if (!bad.empty()) return q.error(400, "invalid", bad);
  sdcard::Busy busy;
  if (!busy) return q.error(409, "no_card", sdcard::notIn());
  FILE *f = fopen(media::fullPath(backup::sdPath(name)).c_str(), "rb");
  if (!f) return q.error(404, "not_found", "There's no backup called " + name + " on the SD card.");
  constexpr size_t CHUNK = 16 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) {
    fclose(f);
    return q.error(503, "busy", "The drive is short of memory. Try again in a moment.");
  }
  q.setHeader("Content-Disposition", "attachment; filename=\"" + name + "\"");
  q.setHeader("Cache-Control", "no-store");
  esp_err_t e = q.begin(200, "application/x-tar");
  for (size_t k; e == ESP_OK && (k = fread(buf, 1, CHUNK, f)) > 0;) e = q.chunk((const char *)buf, k);
  fclose(f);
  heap_caps_free(buf);
  return e == ESP_OK ? q.end() : e;
}

esp_err_t deleteSdBackup(web::Req &q) {
  string err;
  if (!backup::removeSd(q.param(0), &err)) return q.error(err == sdcard::notIn() ? 409 : 404, "not_found", err);
  JsonDoc d;
  d["ok"] = true;
  d["message"] = q.param(0) + " is deleted.";
  return q.json(200, d);
}

// ------------------------------------------------------------------ restore
bool parseMode(const string &s, backup::Mode *m) {
  if (s == "merge") *m = backup::Mode::Merge;
  else if (s == "replace") *m = backup::Mode::Replace;
  else return false;
  return true;
}

// The checks before a restore reads anything. "" or why not (*status set).
string restoreRefusal(int *status) {
  *status = 409;
  if (!media::orphans().empty()) return ORPHANS;
  if (storage::busy()) return "Disks are being moved between the drive's memory and the SD card. Wait for that to finish.";
  if (!media::flushNow(30000)) return STILL_SAVING;
  return "";
}

esp_err_t restoreReply(web::Req &q, const backup::Result &r) {
  JsonDoc rep;
  if (!r.reportJson.empty()) deserializeJson(rep, r.reportJson);
  if (!r.ok) {
    broadcastJob("restore", "failed", "", r.message, 0, 0);
    return q.error(r.status, r.code.c_str(), r.message, &rep);
  }
  broadcastJob("restore", "done", "", r.message, 1, 1);
  const esp_err_t e = q.json(200, rep);
  CONSOLE.println("restore: restarting");
  backup::restartSoon(1000);
  return e;
}

esp_err_t postRestore(web::Req &q) {
  backup::Mode mode;
  if (!parseMode(q.query().get("mode"), &mode))
    return refuse(q, 400, "invalid", "Choose how to restore: mode=merge (add to what's here) or mode=replace.");
  uint32_t parts;
  string err;
  if (!backup::parseParts(q.query().get("parts"), &parts, &err, backup::ALL)) return refuse(q, 400, "invalid", err);
  if (!q.contentLength()) return refuse(q, 400, "invalid", "Send the backup file (.tar) as the request's body.");
  backup::Claim c("a restore");
  if (!c.ok) return refuse(q, 409, "busy", c.busyWith);
  int status;
  err = restoreRefusal(&status);
  if (!err.empty()) return refuse(q, status, "refused", err);
  size_t left = q.contentLength();
  const uint64_t total = left;
  broadcastJob("restore", "running", "", "Receiving the backup…", 0, total);
  const backup::Result r = backup::restore(
      mode, parts, total, [&](uint8_t *buf, size_t len) { return recvSome(q, left, buf, len); },
      [&](uint64_t done, uint64_t all) { broadcastJob("restore", "running", "", "Restoring…", done, all); });
  if (!r.ok && left && !drain(q, left)) {  // refused part-way: the rest of a big body isn't waited for
    q.error(r.status, r.code.c_str(), r.message);
    return ESP_FAIL;
  }
  return restoreReply(q, r);
}

esp_err_t postRestoreFromSd(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  backup::Mode mode;
  if (!parseMode(in["mode"] | "", &mode))
    return q.error(400, "invalid", "Choose how to restore: \"merge\" (add to what's here) or \"replace\".");
  uint32_t parts;
  string err;
  if (!backup::parseParts(in["parts"] | "", &parts, &err, backup::ALL)) return q.error(400, "invalid", err);
  const string name = in["name"] | "";
  err = backup::checkName(name);
  if (!err.empty()) return q.error(400, "invalid", err);
  backup::Claim c("a restore");
  if (!c.ok) return q.error(409, "busy", c.busyWith);
  int status;
  err = restoreRefusal(&status);
  if (!err.empty()) return q.error(status, "refused", err);
  backup::Result r;
  {
    sdcard::Busy busy;
    if (!busy) return q.error(409, "no_card", sdcard::notIn());
    const string path = media::fullPath(backup::sdPath(name));
    struct stat st;
    FILE *f = stat(path.c_str(), &st) == 0 ? fopen(path.c_str(), "rb") : nullptr;
    if (!f) return q.error(404, "not_found", "There's no backup called " + name + " on the SD card.");
    broadcastJob("restore", "running", name, "Restoring " + name + "…", 0, (uint64_t)st.st_size);
    r = backup::restore(
        mode, parts, (uint64_t)st.st_size,
        [&](uint8_t *buf, size_t len) -> int {
          const size_t k = fread(buf, 1, len, f);
          return k ? (int)k : (ferror(f) ? -1 : 0);
        },
        [&](uint64_t done, uint64_t all) { broadcastJob("restore", "running", name, "Restoring…", done, all); });
    fclose(f);
  }
  return restoreReply(q, r);
}

esp_err_t getReport(web::Req &q) {
  const string r = backup::takeReport();
  if (r.empty()) return q.json(200, string("{\"report\":null}"));
  return q.json(200, "{\"report\":" + r + "}");
}

// ------------------------------------------------------------------ factory reset
esp_err_t postFactoryReset(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (string(in["confirm"] | "") != "RESET")
    return q.error(400, "confirm", "Type RESET to confirm: a factory reset can't be undone.");
  backup::Scope scope;
  if (!backup::parseScope(in["scope"] | "", &scope))
    return q.error(400, "invalid", "Choose what to reset: settings, library or everything.");
  const bool eraseSd = in["eraseSd"] | false;
  const string err = backup::factoryReset(scope, eraseSd);
  if (!err.empty()) return q.error(409, "refused", err);
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "The drive is reset and restarting.";
  const esp_err_t e = q.json(200, d);
  backup::restartSoon(1000);
  return e;
}

// ------------------------------------------------------------------ firmware updates
esp_err_t getOta(web::Req &q) {
  JsonDoc d;
  ota::status(d.to<JsonObject>());
  return q.json(200, d);
}

esp_err_t postOta(web::Req &q) {
  const size_t total = q.contentLength();
  if (total < ota::HEADER_BYTES) return refuse(q, 400, "not_firmware", "This file isn't firmware for this drive.");
  backup::Claim c("a firmware update");
  if (!c.ok) return refuse(q, 409, "busy", c.busyWith);
  if (q.query().get("force") != "1" && gwdev::emulatorConnected())
    return refuse(q, 409, "emulator", "Close the emulator first — the drive restarts after the update.");
  if (!media::orphans().empty()) return refuse(q, 409, "unsaved", ORPHANS);
  if (!media::flushNow(30000)) return refuse(q, 409, "unsaved", STILL_SAVING);
  size_t left = total;
  uint8_t head[ota::HEADER_BYTES];
  size_t got = 0;
  while (got < sizeof head) {
    const int k = recvSome(q, left, head + got, sizeof head - got);
    if (k <= 0) {
      q.error(400, "incomplete", "The upload stopped before the firmware arrived.");
      return ESP_FAIL;
    }
    got += (size_t)k;
  }
  ota::Desc desc;
  string err = ota::checkHeader(head, got, &desc);
  if (!err.empty()) return refuse(q, 400, "not_firmware", err, nullptr, left);
  const string from = esp_app_get_description()->version;
  if (ota::compareVersions(desc.version, from) < 0 && q.query().get("allowDowngrade") != "1") {
    JsonDoc det;
    det["from"] = from;
    det["to"] = desc.version;
    return refuse(q, 409, "downgrade",
                  "This is an older firmware (" + desc.version + ") than the drive's (" + from + "). Confirm to go back.",
                  &det, left);
  }
  string f, t;
  int status = 500;
  broadcastJob("update", "running", desc.version, "Writing firmware " + desc.version + "…", 0, total);
  err = ota::update(
      head, got, total, [&](uint8_t *buf, size_t len) { return recvSome(q, left, buf, len); }, &f, &t, &status,
      [&](size_t done, size_t all) { broadcastJob("update", "running", desc.version, "Writing firmware…", done, all); });
  if (!err.empty()) {
    broadcastJob("update", "failed", desc.version, err, 0, total);
    if (left && !drain(q, left)) {
      q.error(status, "update_failed", err);
      return ESP_FAIL;
    }
    return q.error(status, "update_failed", err);
  }
  libstore::savePending();
  broadcastJob("update", "done", desc.version, "Firmware " + t + " is written; the drive restarts.", total, total);
  JsonDoc d;
  d["ok"] = true;
  d["from"] = f;
  d["to"] = t;
  d["message"] = "Firmware " + t + " is written. The drive restarts now and checks it for 30 seconds.";
  const esp_err_t e = q.json(200, d);
  CONSOLE.printf("ota: restarting into %s\n", t.c_str());
  backup::restartSoon(1000);
  return e;
}

esp_err_t postDismiss(web::Req &q) {
  ota::dismissRollback();
  JsonDoc d;
  ota::status(d.to<JsonObject>());
  return q.json(200, d);
}

esp_err_t postRollback(web::Req &q) {
  backup::Claim c("going back to the other firmware");
  if (!c.ok) return q.error(409, "busy", c.busyWith);
  if (!media::orphans().empty()) return q.error(409, "unsaved", ORPHANS);
  if (!media::flushNow(30000)) return q.error(409, "unsaved", STILL_SAVING);
  const string err = ota::bootOther();
  if (!err.empty()) return q.error(409, "refused", err);
  libstore::savePending();
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "The drive restarts into the other firmware.";
  const esp_err_t e = q.json(200, d);
  backup::restartSoon(1000);
  return e;
}

}  // namespace

void beginMaint() {
  web::on(HTTP_GET, "/api/backup", getBackup, web::ASYNC);
  web::on(HTTP_GET, "/api/backup/estimate", getEstimate, web::ASYNC);
  web::on(HTTP_POST, "/api/backup/to-sd", postToSd, web::ASYNC);
  web::on(HTTP_GET, "/api/backup/job", getJob);
  web::on(HTTP_POST, "/api/backup/cancel", postCancel);
  web::on(HTTP_GET, "/api/backup/list", getList, web::ASYNC);
  web::on(HTTP_GET, "/api/backup/sd/*", getSdBackup, web::ASYNC);
  web::on(HTTP_DELETE, "/api/backup/sd/*", deleteSdBackup, web::ASYNC);
  web::on(HTTP_POST, "/api/restore", postRestore, web::ASYNC | web::RAW_BODY);
  web::on(HTTP_POST, "/api/restore/from-sd", postRestoreFromSd, web::ASYNC);
  web::on(HTTP_GET, "/api/restore/report", getReport, web::ASYNC);
  web::on(HTTP_POST, "/api/system/factory-reset", postFactoryReset, web::ASYNC);
  web::on(HTTP_GET, "/api/ota", getOta);
  web::on(HTTP_POST, "/api/ota", postOta, web::ASYNC | web::RAW_BODY);
  web::on(HTTP_POST, "/api/ota/dismiss", postDismiss, web::ASYNC);  // an NVS write
  web::on(HTTP_POST, "/api/ota/rollback", postRollback, web::ASYNC);
  webui::addPage({"maintenance", "Maintenance", "Backup, restore, firmware update and restart.", "tools",
                  "pages/maintenance.js", 90, nullptr, "setup"});
}

}  // namespace api
