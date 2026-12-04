// api_storage.cpp - the storage API: both volumes, browsing, downloading and deleting files, the
// SD card (format, safely remove, mount, speed test), moving disk images between the volumes,
// the jobs, and changes waiting for an SD card that was taken out. The `storage` state provider,
// SD toasts and the Storage page. See docs/web-api.md §9.
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "StoragePaths.h"
#include "api.h"
#include "app.h"
#include "esp_heap_caps.h"
#include "label_store.h"
#include "library_store.h"
#include "media.h"
#include "sdcard.h"
#include "settings_nvs.h"
#include "storage.h"
#include "web.h"
#include "web_ws.h"
#include "webui.h"

namespace api {

namespace {

using std::string;
using storepath::Volume;

string S(const library::Str &s) { return string(s.data(), s.size()); }

string iso(time_t t) {
  if (t < 946684800) return "";  // before 2000: no clock when it was written
  struct tm g;
  gmtime_r(&t, &g);
  char b[24];
  strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g);
  return b;
}

esp_err_t libFail(web::Req &q, const library::Result &r) {
  switch (r.err) {
    case library::Err::NotFound: return q.error(404, "not_found", r.message);
    case library::Err::Conflict: return q.error(409, "conflict", r.message);
    case library::Err::InUse: return q.error(409, "in_drive", r.message);
    case library::Err::System: return q.error(409, "system", r.message);
    case library::Err::Storage: return q.error(409, "storage", r.message);
    default: return q.error(400, "invalid", r.message);
  }
}

// The volume in the URL; false (error sent) if it isn't one.
bool volumeParam(web::Req &q, Volume *v) {
  if (storepath::parseVolume(q.param(0), v)) return true;
  q.error(404, "not_found", "There's no storage called '" + q.param(0) + "'. Use internal or sd.");
  return false;
}

// The path in ?path= / ?dir=, checked; false (error sent) if it isn't valid.
bool pathParam(web::Req &q, const char *key, bool allowRoot, string *rel) {
  *rel = q.query().get(key);
  if (rel->empty() && allowRoot) *rel = "/";
  const string why = storepath::checkUserPath(*rel, allowRoot);
  if (!why.empty()) {
    q.error(400, "invalid", why);
    return false;
  }
  return true;
}

// Library files: live disks by path, and the Trashcan's files.
struct LibFiles {
  std::map<string, string> live, trashed;  // path -> disk id
};
LibFiles libFiles() {
  LibFiles f;
  libstore::read([&](const library::Library &lib) {
    for (const library::Disk *d : lib.disks()) f.live[S(d->path)] = S(d->id);
    for (const library::Disk *d : lib.disks(true)) {
      const string p = S(d->path);
      const string dir = storepath::volumeOf(p) == Volume::Sd ? sdcard::folder("trash") : "/trash";
      f.trashed[dir + "/" + S(d->id) + "-" + string(storepath::fileName(p))] = S(d->id);
    }
  });
  return f;
}

// A disk from the SD card is in the drive, loading, or about to go in.
bool sdDiskInDrive() {
  const media::Status s = media::status();
  auto sd = [&](int i) { return i >= 0 && i < (int)s.disks.size() && storepath::volumeOf(s.disks[i]) == Volume::Sd; };
  return storepath::volumeOf(s.path) == Volume::Sd || sd(s.disk) || sd(s.pendingDisk);
}

// ------------------------------------------------------------------ GET /api/storage (ASYNC)
void sdJson(JsonObject o) {
  const sdcard::Info i = sdcard::info();
  o["present"] = i.present;
  o["mounted"] = i.mounted;
  o["ejected"] = i.ejected;
  o["type"] = i.type;
  o["name"] = i.name;
  o["fs"] = i.fs;
  o["totalB"] = i.totalB;
  o["freeB"] = i.freeB;
  o["usedB"] = i.totalB > i.freeB ? i.totalB - i.freeB : 0;
  o["cardB"] = i.cardB;
  o["mhz"] = i.khz / 1000;
  o["forced"] = i.forced;
  o["error"] = i.error;
  o["root"] = "sd:" + sdcard::root();
}

void orphansJson(JsonArray a) {
  const uint64_t card = sdcard::cardId();
  for (const media::Orphan &o : media::orphans()) {
    JsonObject x = a.add<JsonObject>();
    x["id"] = o.id;
    x["path"] = o.path;
    x["name"] = string(storepath::fileName(o.path));
    x["sectors"] = o.sectors;
    x["bytes"] = o.bytes;
    x["sinceS"] = (millis() - o.sinceMs) / 1000;
    x["otherCard"] = card != 0 && card != o.card;  // a different card is in now
  }
}

esp_err_t getStorage(web::Req &q) {
  JsonDoc d;
  const storage::Space s = storage::internalSpace();
  JsonObject in = d["internal"].to<JsonObject>();
  in["totalB"] = s.totalB;
  in["usedB"] = s.usedB;
  in["freeB"] = s.freeB;
  sdJson(d["sd"].to<JsonObject>());
  JsonObject t = d["targets"].to<JsonObject>();
  t["images"] = settings::registry().get("storage.images");
  t["labels"] = settings::registry().get("storage.labels");
  string err;
  const Volume now = storage::targetFor(storage::Kind::Images, &err);
  t["imagesNow"] = now == Volume::None ? "" : storepath::volumeName(now);
  t["imagesError"] = err;
  orphansJson(d["orphans"].to<JsonArray>());
  d["trashBytes"] = libstore::trashBytes();
  d["jobsBusy"] = storage::busy();
  return q.json(200, d);
}

// ------------------------------------------------------------------ files (ASYNC)
struct Entry {
  string name;
  bool dir;
  uint64_t bytes;
  time_t mtime;
};

esp_err_t getFiles(web::Req &q) {
  Volume v;
  string rel;
  if (!volumeParam(q, &v) || !pathParam(q, "dir", true, &rel)) return ESP_OK;
  const string path = storepath::onVolume(v, rel);
  std::unique_ptr<sdcard::Busy> busy;
  if (v == Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return q.error(409, "no_card", sdcard::notIn());
  }
  const string vfs = v == Volume::Sd ? string(sdcard::MOUNT) + (rel == "/" ? "" : rel) : media::fullPath(rel == "/" ? "" : rel);
  DIR *dir = opendir(vfs.empty() ? "/" : vfs.c_str());
  if (!dir) return q.error(404, "not_found", "There's no folder " + rel + ".");
  std::vector<Entry> list;
  bool more = false;
  while (struct dirent *e = readdir(dir)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if (list.size() >= 1000) {
      more = true;
      break;
    }
    struct stat st = {};
    stat((vfs + "/" + e->d_name).c_str(), &st);
    list.push_back({e->d_name, S_ISDIR(st.st_mode), S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size, st.st_mtime});
  }
  closedir(dir);
  busy.reset();
  std::sort(list.begin(), list.end(), [](const Entry &a, const Entry &b) {
    if (a.dir != b.dir) return a.dir;
    return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
  });
  const LibFiles lf = libFiles();
  const media::Status ms = media::status();
  JsonDoc d;
  d["vol"] = storepath::volumeName(v);
  d["dir"] = rel;
  d["more"] = more;
  JsonArray a = d["entries"].to<JsonArray>();
  for (const Entry &e : list) {
    JsonObject o = a.add<JsonObject>();
    const string p = storepath::onVolume(v, storepath::join(rel, e.name));
    o["name"] = e.name;
    o["dir"] = e.dir;
    o["bytes"] = e.bytes;
    const string m = iso(e.mtime);
    if (m.empty()) o["mtime"] = nullptr;
    else o["mtime"] = m;
    auto it = lf.live.find(p);
    if (it != lf.live.end()) o["inLibrary"] = it->second;
    else o["inLibrary"] = nullptr;
    auto tt = lf.trashed.find(p);
    if (tt != lf.trashed.end()) o["inTrash"] = tt->second;
    o["inDrive"] = !e.dir && ms.path == p;
    o["system"] = v == Volume::Internal && (p == "/db" || startsWith(p, "/db/"));
  }
  d["count"] = a.size();
  return q.json(200, d);
}

esp_err_t getFile(web::Req &q) {
  Volume v;
  string rel;
  if (!volumeParam(q, &v) || !pathParam(q, "path", false, &rel)) return ESP_OK;
  std::unique_ptr<sdcard::Busy> busy;
  if (v == Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return q.error(409, "no_card", sdcard::notIn());
  }
  const string vfs = v == Volume::Sd ? string(sdcard::MOUNT) + rel : media::fullPath(rel);
  struct stat st;
  if (stat(vfs.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) return q.error(404, "not_found", "There's no file " + rel + ".");
  FILE *f = fopen(vfs.c_str(), "rb");
  if (!f) return q.error(404, "not_found", "The file couldn't be opened.");
  constexpr size_t CHUNK = 8192;
  char *buf = (char *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) {
    fclose(f);
    return q.error(503, "busy", "The drive is short of memory. Try again in a moment.");
  }
  string name(storepath::fileName(rel));
  for (char &c : name)
    if (c == '"' || c == '\\' || (unsigned char)c < 0x20) c = '_';
  q.setHeader("Content-Disposition", "attachment; filename=\"" + name + "\"");
  q.setHeader("Cache-Control", "no-store");
  esp_err_t e = q.begin(200, "application/octet-stream");
  for (size_t n; e == ESP_OK && (n = fread(buf, 1, CHUNK, f)) > 0;) e = q.chunk(buf, n);
  fclose(f);
  heap_caps_free(buf);
  return e == ESP_OK ? q.end() : e;
}

esp_err_t deleteFileRoute(web::Req &q) {
  Volume v;
  string rel;
  if (!volumeParam(q, &v) || !pathParam(q, "path", false, &rel)) return ESP_OK;
  const string p = storepath::onVolume(v, rel);
  if (v == Volume::Internal && (rel == "/db" || startsWith(rel, "/db/")))
    return q.error(409, "system", "That is the library itself: it can't be deleted here.");
  const LibFiles lf = libFiles();
  if (lf.live.count(p)) return q.error(409, "in_library", "This file is a disk in the library. Delete it from the Library instead.");
  if (lf.trashed.count(p)) return q.error(409, "in_library", "This file belongs to a disk in the Trashcan. Empty the Trashcan instead.");
  if (media::fileInUse(p)) return q.error(409, "in_drive", "This file is in the drive. Eject it first.");
  std::unique_ptr<sdcard::Busy> busy;
  if (v == Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return q.error(409, "no_card", sdcard::notIn());
  }
  const string vfs = v == Volume::Sd ? string(sdcard::MOUNT) + rel : media::fullPath(rel);
  struct stat st;
  if (stat(vfs.c_str(), &st) != 0) return q.error(404, "not_found", "There's no file " + rel + ".");
  bool ok;
  if (S_ISDIR(st.st_mode)) {
    ok = rmdir(vfs.c_str()) == 0;
    if (!ok) return q.error(409, "not_empty", "Only an empty folder can be deleted. Delete what's in it first.");
  } else {
    ok = unlink(vfs.c_str()) == 0;
    if (!ok) return q.error(500, "storage", "The file couldn't be deleted.");
  }
  if (v == Volume::Sd) sdcard::noteWritten();
  CONSOLE.printf("storage: deleted %s\n", p.c_str());
  JsonDoc d;
  d["ok"] = true;
  d["message"] = string(storepath::fileName(rel)) + " is deleted.";
  return q.json(200, d);
}

// ------------------------------------------------------------------ the SD card (ASYNC)
esp_err_t okMessage(web::Req &q, bool ok, const string &msg, int failStatus, const char *code) {
  if (!ok) return q.error(failStatus, code, msg);
  JsonDoc d;
  d["ok"] = true;
  d["message"] = msg;
  return q.json(200, d);
}

esp_err_t postFormat(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (strcmp(in["confirm"] | "", "FORMAT") != 0)
    return q.error(400, "invalid", "Type FORMAT to confirm: everything on the card will be erased.");
  if (sdDiskInDrive()) return q.error(409, "in_drive", "A disk from the SD card is in the drive. Eject it first.");
  if (!media::orphans().empty())
    return q.error(409, "unsaved", "Changes to a disk on an SD card are still waiting to be saved. Save or discard them first.");
  if (storage::busy()) return q.error(409, "busy", "Disk images are being moved. Wait until that's finished.");
  if (!media::flushNow(30000)) return q.error(503, "unsaved", "The drive couldn't finish saving disk changes. Try again in a moment.");
  string msg;
  const bool ok = sdcard::format(&msg);
  return okMessage(q, ok, msg, 500, "storage");
}

esp_err_t postEject(web::Req &q) {
  const bool sdIn = sdDiskInDrive();
  if (sdIn) media::remove();  // its changes are saved before the card is unmounted
  if (!media::flushNow(30000)) return q.error(503, "unsaved", "The drive couldn't finish saving disk changes. Try again in a moment.");
  if (storage::busy()) return q.error(409, "busy", "Disk images are being moved. Wait until that's finished.");
  string msg;
  const bool ok = sdcard::eject(&msg);
  if (!ok) return q.error(409, "no_card", msg);
  JsonDoc d;
  d["ok"] = true;
  d["ejectedDisk"] = sdIn;
  d["message"] = sdIn ? "The disk from the SD card left the drive. " + msg : msg;
  return q.json(200, d);
}

esp_err_t postMount(web::Req &q) {
  string msg;
  const bool ok = sdcard::mountNow(&msg);
  return okMessage(q, ok, msg, 409, "no_card");
}

esp_err_t postSpeed(web::Req &q) {
  if (!sdcard::mounted()) return q.error(409, "no_card", sdcard::notIn());
  const sdcard::Speed s = sdcard::speedTest(4u << 20);
  if (!s.ok) return q.error(500, "storage", s.error);
  JsonDoc d;
  d["ok"] = true;
  d["bytes"] = s.bytes;
  d["writeMBs"] = (double)(int)(s.writeMBs * 100 + 0.5) / 100;
  d["readMBs"] = (double)(int)(s.readMBs * 100 + 0.5) / 100;
  char b[120];
  snprintf(b, sizeof b, "Writing %.2f MB/s, reading %.2f MB/s.", s.writeMBs, s.readMBs);
  d["message"] = b;
  return q.json(200, d);
}

// ------------------------------------------------------------------ moves and jobs
void jobJson(JsonObject o, const storage::Job &j) {
  o["id"] = j.id;
  o["kind"] = j.kind;
  o["state"] = j.state;
  o["diskId"] = j.diskId;
  o["what"] = j.what;
  o["name"] = j.name;
  o["from"] = j.from;
  o["to"] = j.to;
  o["path"] = j.path;
  o["done"] = j.done;
  o["total"] = j.total;
  o["pct"] = j.total ? (int)(j.done * 100 / j.total) : (j.state == "done" ? 100 : 0);
  o["batch"] = j.batch;
  o["k"] = j.k;
  o["n"] = j.n;
  o["msg"] = j.message;
}

esp_err_t postMove(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  Volume to;
  if (!storepath::parseVolume(in["to"] | "", &to)) return q.error(400, "invalid", "Say where to: {\"to\": \"sd\"} or {\"to\": \"internal\"}.");
  const library::Result c = libstore::checkMove(q.param(0), to);
  if (!c.ok()) return libFail(q, c);
  string err;
  const uint32_t id = storage::queueMove(q.param(0), to, &err);
  if (!id) return q.error(409, "conflict", err);
  JsonDoc d;
  d["ok"] = true;
  d["job"] = id;
  d["message"] = "Moving the disk.";
  return q.json(202, d);
}

esp_err_t postMoveAll(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  Volume from, to;
  if (!storepath::parseVolume(in["from"] | "", &from) || !storepath::parseVolume(in["to"] | "", &to) || from == to)
    return q.error(400, "invalid", "Say where from and to: {\"from\": \"internal\", \"to\": \"sd\"}.");
  const string kind = in["kind"] | "images";
  if (kind != "images" && kind != "labels") return q.error(400, "invalid", "kind is images or labels.");
  JsonDoc d;
  d["ok"] = true;
  JsonArray jobs = d["jobs"].to<JsonArray>();
  JsonArray skipped = d["skipped"].to<JsonArray>();
  const bool forLabels = kind == "labels";
  if (to == Volume::Sd && !sdcard::mounted()) return q.error(409, "no_card", sdcard::notIn());
  std::vector<std::pair<string, string>> disks;  // id, name (collections for labels)
  libstore::read([&](const library::Library &lib) {
    if (forLabels) {
      for (const library::Collection *c : lib.collections())
        if (!c->label.empty() && storepath::volumeOf(c->label) == from) disks.emplace_back(S(c->id), S(c->name));
      return;
    }
    for (const library::Disk *x : lib.disks())
      if (!x->system && storepath::volumeOf(x->path) == from) disks.emplace_back(S(x->id), S(x->name));
  });
  std::vector<string> go;
  for (const auto &x : disks) {
    const library::Result c = forLabels ? labels::checkMove(x.first, to) : libstore::checkMove(x.first, to);
    if (c.ok()) {
      go.push_back(x.first);
    } else {
      JsonObject s = skipped.add<JsonObject>();
      s["id"] = x.first;
      s["name"] = x.second;
      s["why"] = c.message;
    }
  }
  const uint32_t batch = storage::newBatch();
  int k = 0;
  for (const string &id : go) {
    string err;
    const uint32_t j = forLabels ? storage::queueLabelMove(id, to, &err, batch, ++k, (int)go.size())
                              : storage::queueMove(id, to, &err, batch, ++k, (int)go.size());
    if (j) jobs.add(j);
  }
  d["batch"] = batch;
  d["queued"] = jobs.size();
  char b[160];
  snprintf(b, sizeof b, forLabels ? "Moving %u label picture%s%s." : "Moving %u disk image%s%s.", (unsigned)jobs.size(),
           jobs.size() == 1 ? "" : "s",
           skipped.size() ? "; some stay where they are (see the list)" : "");
  d["message"] = jobs.size() ? b : "There's nothing to move.";
  return q.json(jobs.size() ? 202 : 200, d);
}

esp_err_t getJobs(web::Req &q) {
  JsonDoc d;
  JsonArray a = d["jobs"].to<JsonArray>();
  for (const storage::Job &j : storage::jobs()) jobJson(a.add<JsonObject>(), j);
  return q.json(200, d);
}

esp_err_t postCancel(web::Req &q) {
  const uint32_t id = (uint32_t)strtoul(q.param(0).c_str(), nullptr, 10);
  if (!storage::cancel(id)) return q.error(404, "not_found", "That job has already finished, or there's no such job.");
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "Stopping.";
  return q.json(200, d);
}

// ------------------------------------------------------------------ orphans
esp_err_t postOrphanSave(web::Req &q) {
  const uint32_t id = (uint32_t)strtoul(q.param(0).c_str(), nullptr, 10);
  string path, err;
  if (!media::saveOrphan(id, &path, &err)) return q.error(409, "storage", err);
  JsonDoc d;
  d["ok"] = true;
  d["path"] = path;
  d["message"] = "Saved in the drive's memory as " + string(storepath::fileName(path)) + ", and added to the library.";
  return q.json(200, d);
}

esp_err_t postOrphanDiscard(web::Req &q) {
  const uint32_t id = (uint32_t)strtoul(q.param(0).c_str(), nullptr, 10);
  if (!media::discardOrphan(id)) return q.error(404, "not_found", "Those changes aren't waiting any more.");
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "The changes were discarded.";
  return q.json(200, d);
}

void storageState(JsonObject o) {
  const media::Status s = media::status();
  o["orphans"] = (uint32_t)media::orphans().size();
  o["orphanSectors"] = s.orphanSectors;
  o["jobs"] = storage::busy();
}

}  // namespace

void beginStorage() {
  // The file systems' free space (LittleFS walks its blocks) and the Trashcan's size: ~50 ms of CPU.
  web::on(HTTP_GET, "/api/storage", getStorage, web::ASYNC | web::MAIN_PRIO);
  web::on(HTTP_GET, "/api/storage/*/files", getFiles, web::ASYNC);
  web::on(HTTP_DELETE, "/api/storage/*/files", deleteFileRoute, web::ASYNC);
  web::on(HTTP_GET, "/api/storage/*/file", getFile, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/sd/format", postFormat, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/sd/eject", postEject, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/sd/mount", postMount, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/sd/speedtest", postSpeed, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/move-all", postMoveAll, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/orphans/*/save", postOrphanSave, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/orphans/*/discard", postOrphanDiscard);
  web::on(HTTP_POST, "/api/disks/*/move", postMove, web::ASYNC);
  web::on(HTTP_GET, "/api/jobs", getJobs);
  web::on(HTTP_POST, "/api/jobs/*/cancel", postCancel);
  state::provide("storage", storageState, 500);
  media::onNotice([](const char *level, const std::string &text) { webws::toast(level, text); });
  sdcard::onEvent([](sdcard::Event e, uint64_t, bool removed) {
    if (e == sdcard::Event::Mounted) {
      char b[96];
      snprintf(b, sizeof b, "The SD card is ready: %.1f GB free.", sdcard::info().freeB / 1e9);
      webws::toast("info", b);
    } else if (e == sdcard::Event::Unmounted && removed) {
      webws::toast("info", "The SD card was taken out.");
    }
  });
  webui::addPage({"storage", "Storage", "Space on the drive and the SD card, and where new files go.", "sd",
                  "pages/storage.js", 60, nullptr});
}

}  // namespace api
