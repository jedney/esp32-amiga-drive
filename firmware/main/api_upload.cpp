// api_upload.cpp - getting disk images onto the drive and off it again (docs/web-api.md §8):
// uploads (the raw ADF as the request body), blank formatted disks, downloads (the disk in the
// drive comes from its RAM copy, so the Amiga's latest writes are included), the storage rescan
// (image files copied onto the card on a PC) and importing what it found, and a raw file write
// for the storage volumes.
//
// Every route here is ASYNC (a web worker): they read and write files. One upload or blank disk
// at a time: its image waits in PSRAM (at most 1.76 MB) until it is written in one pass.
#include <ctype.h>
#include <dirent.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "AdfDir.h"
#include "AdfFormat.h"
#include "DiskName.h"
#include "StoragePaths.h"
#include "api.h"
#include "app.h"
#include "catalogue.h"
#include "library_store.h"
#include "media.h"
#include "net.h"
#include "sdcard.h"
#include "storage.h"
#include "web.h"
#include "web_ws.h"

namespace api {

namespace {

using library::Disk;
using library::Err;
using library::Library;
using library::Result;
using std::string;
using storepath::Volume;

constexpr size_t DRAIN_LIMIT = 2 * 1024 * 1024;  // a refused body up to this size is read (and dropped)
constexpr size_t FILE_LIMIT = 2 * 1024 * 1024;   // PUT /api/storage/{vol}/file

string S(const library::Str &s) { return string(s.data(), s.size()); }

// One image in PSRAM at a time (uploads and blank disks).
std::atomic<bool> imageBusy{false};
struct ImageSlot {
  bool ok;
  ImageSlot() : ok(!imageBusy.exchange(true)) {}
  ~ImageSlot() {
    if (ok) imageBusy = false;
  }
};

struct PsramBuf {
  uint8_t *p = nullptr;
  explicit PsramBuf(size_t n) { p = (uint8_t *)heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
  ~PsramBuf() { heap_caps_free(p); }
};

// Reads and drops the rest of a body the route refuses, so the browser gets the answer (it is
// still sending). False when it is too big to wait for: the connection is closed instead.
bool drain(web::Req &q) {
  size_t left = q.contentLength();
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

// An error for a request whose body hasn't been read.
esp_err_t refuse(web::Req &q, int status, const char *code, const string &msg, const JsonDocument *detail = nullptr) {
  const bool drained = drain(q);
  q.error(status, code, msg, detail);
  return drained ? ESP_OK : ESP_FAIL;
}

// Receives exactly n bytes into buf, feeding CRC32 and SHA-1. False (error sent) when the
// client stops sending.
bool receive(web::Req &q, uint8_t *buf, size_t n, uint32_t *crc, adffmt::Sha1 *sha) {
  size_t got = 0;
  int stalls = 0;
  while (got < n) {
    const size_t want = n - got < 16384 ? n - got : 16384;
    const int k = httpd_req_recv(q.raw(), (char *)buf + got, want);
    if (k == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 3) continue;  // 10 s each
    if (k <= 0) {
      q.error(400, "incomplete", "The upload stopped before all of the file arrived. Try again.");
      return false;
    }
    stalls = 0;
    *crc = adffmt::crc32(buf + got, (size_t)k, *crc);
    sha->update(buf + got, (size_t)k);
    got += (size_t)k;
  }
  return true;
}

void job(uint32_t id, const char *state, const string &name, const string &msg) {
  JsonDoc d;
  d["t"] = "job";
  d["id"] = id;
  d["kind"] = "upload";
  d["state"] = state;
  d["name"] = name;
  d["msg"] = msg;
  string s;
  serializeJson(d, s);
  webws::broadcast("job", s);
}
std::atomic<uint32_t> nextJob{1};

int statusOf(const Result &r) {
  switch (r.err) {
    case Err::NotFound: return 404;
    case Err::Conflict: return 409;
    case Err::Storage: return 500;
    default: return 400;
  }
}
const char *codeOf(const Result &r) {
  switch (r.err) {
    case Err::NotFound: return "not_found";
    case Err::Conflict: return "conflict";
    case Err::Storage: return "storage";
    default: return "invalid";
  }
}

// Where a new disk goes: ?location= / "location": auto (storage.images), internal or sd.
bool target(const string &loc, Volume *v, string *err) {
  if (loc.empty() || loc == "auto") {
    *v = storage::targetFor(storage::Kind::Images, err);
    return *v != Volume::None;
  }
  if (!storepath::parseVolume(loc, v)) {
    *err = "location is auto, internal or sd.";
    return false;
  }
  if (*v == Volume::Sd && !sdcard::mounted()) {
    *err = sdcard::notIn();
    return false;
  }
  return true;
}

// The volume name and DOS type of an ADF in RAM.
void volumeOf(const uint8_t *img, size_t n, Disk *d) {
  struct Ctx {
    const uint8_t *p;
    size_t n;
  } c{img, n};
  adfdir::ReadBlock rb = [](void *ctx, uint32_t b, uint8_t *out) {
    const Ctx *x = (const Ctx *)ctx;
    if ((size_t)(b + 1) * 512 > x->n) return false;
    memcpy(out, x->p + (size_t)b * 512, 512);
    return true;
  };
  string v;
  if (adfdir::volumeName(rb, &c, (uint32_t)(n / 512), v)) d->volume.assign(adfdir::latin1ToUtf8(v));
  if (memcmp(img, "DOS", 3) == 0) d->dos.assign(adfdir::dosTypeName(img[3]));
}

void suggestJson(JsonObject o, const library::NameParts &p) {
  o["base"] = p.base;
  o["n"] = p.n;
  o["of"] = p.of;
  if (p.year) o["year"] = p.year;
  else o["year"] = nullptr;
  o["publisher"] = p.publisher;
}

string stemOf(const string &fileName) {
  return fileName.size() > 4 ? fileName.substr(0, fileName.size() - 4) : fileName;
}

// The non-trashed disk with this SHA-1, if any.
bool duplicateOf(const string &sha1, string *id, string *name) {
  bool found = false;
  libstore::read([&](const Library &lib) {
    for (const Disk *d : lib.disks())
      if (S(d->sha1) == sha1) {
        *id = S(d->id);
        *name = S(d->name);
        found = true;
        return;
      }
  });
  return found;
}

// The catalogue link from ?catalogueId=&catalogueDisk=&catalogueOf= (the user's choice). False
// (with *err) when it isn't valid; true and nothing set when absent.
bool userCatalogue(const webutil::Query &qs, Disk *d, string *title, string *err) {
  if (!qs.has("catalogueId")) return true;
  const string id = qs.get("catalogueId");
  *err = Library::checkCatalogueId(id);
  if (!err->empty()) return false;
  long long disk = 0, of = 0;
  if (!qs.getInt("catalogueDisk", &disk) || disk < 1 || disk > 24) {
    *err = "catalogueDisk must be a disk number from 1 to 24.";
    return false;
  }
  if (qs.has("catalogueOf") && (!qs.getInt("catalogueOf", &of) || of < 0 || of > 20)) {
    *err = "catalogueOf must be a number from 0 to 20.";
    return false;
  }
  catalogue::Title t;
  if (catalogue::present()) {
    if (!catalogue::title(id, &t)) {
      *err = "There's no title with the ID '" + id + "' in the catalogue.";
      return false;
    }
    *title = t.name;
  }
  d->catalogue.assign(id);
  d->catalogueDisk = (int)disk;
  d->catalogueOf = (int)of;
  return true;
}

// Adds the image (in RAM) and replies with the disk (201), or the error.
esp_err_t store(web::Req &q, const uint8_t *img, size_t n, libstore::NewImage &ni, const library::NameParts *suggest) {
  const uint32_t jid = nextJob++;
  job(jid, "running", S(ni.disk.name), "Saving " + S(ni.disk.name) + (ni.volume == Volume::Sd ? " on the SD card…" : " in the drive's memory…"));
  string path, collErr;
  const uint32_t t0 = millis();
  const Result r = libstore::addImage(img, n, ni, &path, &collErr);
  if (!r.ok()) {
    job(jid, "failed", S(ni.disk.name), r.message);
    return q.error(statusOf(r), codeOf(r), r.message);
  }
  job(jid, "done", S(ni.disk.name), S(ni.disk.name) + " is in the library.");
  JsonDoc d;
  diskRecord(r.id, d);
  d["writeMs"] = millis() - t0;
  if (suggest) suggestJson(d["suggest"].to<JsonObject>(), *suggest);
  if (!collErr.empty()) d["collectionError"] = collErr;
  return q.json(201, d);
}

// ------------------------------------------------------------------ POST /api/disks/upload
esp_err_t postUpload(web::Req &q) {
  const webutil::Query &qs = q.query();
  const size_t n = q.contentLength();
  if (n != adffmt::DD_BYTES && n != adffmt::HD_BYTES)
    return refuse(q, 400, "not_adf", "This isn't an Amiga disk image: ADF files are 880 KB or 1.76 MB.");
  const string given = qs.get("name");
  const string fileName = storepath::safeImageName(given);
  if (fileName.empty()) return refuse(q, 400, "invalid", "Give the file's name (?name=…), with at least one letter or digit.");
  Volume v;
  string err;
  if (!target(qs.get("location"), &v, &err)) return refuse(q, 409, "no_target", err);
  libstore::NewImage ni;
  ni.volume = v;
  ni.fileName = fileName;
  ni.collection = qs.get("collection");
  long long pos = 0;
  if (qs.has("disk") && (!qs.getInt("disk", &pos) || pos < 1 || pos > 10)) return refuse(q, 400, "invalid", "disk must be a place in the collection, 1 to 10.");
  ni.position = (int)pos;
  string catTitle;
  if (!userCatalogue(qs, &ni.disk, &catTitle, &err)) return refuse(q, 400, "invalid", err);
  const string room = libstore::roomFor(v, n);
  if (!room.empty()) return refuse(q, 507, "no_space", room);
  ImageSlot slot;
  if (!slot.ok) return refuse(q, 503, "busy", "Another disk is being saved. Try again in a moment.");
  PsramBuf buf(n);
  if (!buf.p) return refuse(q, 503, "busy", "The drive is short of memory. Try again in a moment.");

  uint32_t crc = 0;
  adffmt::Sha1 sha;
  const uint32_t t0 = millis();
  if (!receive(q, buf.p, n, &crc, &sha)) return ESP_FAIL;
  const uint32_t recvMs = millis() - t0;
  Disk &d = ni.disk;
  d.crc32.assign(adffmt::crcHex(crc));
  d.sha1.assign(sha.hex());
  string dupId, dupName;
  if (qs.get("allowDuplicate") != "1" && duplicateOf(S(d.sha1), &dupId, &dupName)) {
    JsonDoc det;
    det["id"] = dupId;
    det["name"] = dupName;
    return q.error(409, "duplicate", "This disk is already in your library, as " + dupName + ".", &det);
  }
  volumeOf(buf.p, n, &d);
  const library::NameParts np = library::parseDiskName(stemOf(fileName));
  const string name = Library::cleanName(stemOf(fileName));
  d.name.assign(name.empty() ? "Disk" : name);
  // Recognised by its CRC32 when the user chose nothing: the one title holding it.
  if (d.catalogue.empty() && catalogue::present()) {
    const std::vector<catalogue::Match> m = catalogue::lookup(crc, 2);
    if (m.size() == 1) {
      d.catalogue.assign(m[0].title.id);
      d.catalogueDisk = m[0].disk;
      d.catalogueOf = m[0].of;
      catTitle = m[0].title.name;
      if (!m[0].title.publisher.empty() && np.publisher.empty()) d.publisher.assign(m[0].title.publisher);
      if (m[0].title.year && !np.year) d.year = m[0].title.year;
    }
  }
  const string userTitle = qs.get("title");
  d.title.assign(!userTitle.empty() ? userTitle : !catTitle.empty() ? catTitle : np.base);
  if (d.publisher.empty()) d.publisher.assign(np.publisher);
  if (!d.year) d.year = np.year;
  CONSOLE.printf("upload: %s, %u bytes in %lu ms (%.2f MB/s)\n", fileName.c_str(), (unsigned)n, (unsigned long)recvMs,
                 recvMs ? n / 1048.576 / recvMs : 0.0);
  return store(q, buf.p, n, ni, &np);
}

// ------------------------------------------------------------------ POST /api/disks/blank
esp_err_t postBlank(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  const string name = in["name"] | "";
  const string fileName = storepath::safeImageName(name);
  if (fileName.empty()) return q.error(400, "invalid", "Give the new disk a name.");
  const string cleaned = Library::cleanName(stemOf(fileName));
  string volume = in["volume"] | "";
  if (volume.empty()) {  // the disk's name, cut to what AmigaDOS takes
    for (char c : cleaned)
      if (c != ':' && c != '/') volume += c;
    string l1;
    while (!volume.empty() && !adffmt::checkVolumeName(volume, &l1).empty() && volume.size() > 0) {
      // too long or not Latin-1: drop characters from the end until it fits
      volume.pop_back();
      while (!volume.empty() && ((unsigned char)volume.back() & 0xC0) == 0x80) volume.pop_back();
    }
    if (volume.empty()) volume = "Empty";
  }
  string l1;
  const string why = adffmt::checkVolumeName(volume, &l1);
  if (!why.empty()) return q.error(400, "invalid", why);
  if (!in["hd"].isNull() && !in["hd"].is<bool>()) return q.error(400, "invalid", "hd must be true or false.");
  const bool hd = in["hd"] | false;
  uint8_t fs = 0;  // OFS: every Kickstart reads it (1.3 can't read FFS floppies)
  const string fsName = in["fs"] | "OFS";
  if (!adffmt::parseDosType(fsName, &fs)) return q.error(400, "invalid", "The file system must be OFS, FFS, OFS-INTL or FFS-INTL.");
  Volume v;
  string err;
  if (!target(in["location"] | "", &v, &err)) return q.error(409, "no_target", err);
  libstore::NewImage ni;
  ni.volume = v;
  ni.fileName = fileName;
  ni.collection = in["collection"] | "";
  ni.position = in["disk"] | 0;
  const size_t n = hd ? adffmt::HD_BYTES : adffmt::DD_BYTES;
  const string room = libstore::roomFor(v, n);
  if (!room.empty()) return q.error(507, "no_space", room);
  ImageSlot slot;
  if (!slot.ok) return q.error(503, "busy", "Another disk is being saved. Try again in a moment.");
  PsramBuf buf(n);
  if (!buf.p) return q.error(503, "busy", "The drive is short of memory. Try again in a moment.");
  const string f = adffmt::formatAdf(buf.p, hd, fs, volume, net::timeValid() ? (int64_t)time(nullptr) : 0);
  if (!f.empty()) return q.error(400, "invalid", f);
  Disk &d = ni.disk;
  d.name.assign(cleaned.empty() ? "Blank disk" : cleaned);
  d.crc32.assign(adffmt::crcHex(adffmt::crc32(buf.p, n)));
  adffmt::Sha1 sha;
  sha.update(buf.p, n);
  d.sha1.assign(sha.hex());
  d.volume.assign(volume);
  d.dos.assign(adfdir::dosTypeName(fs));
  d.notes.assign("A blank formatted disk.");
  d.catalogueNone = true;  // nothing to recognise
  return store(q, buf.p, n, ni, nullptr);
}

// ------------------------------------------------------------------ GET /api/disks/{id}/image
// "name.adf" for Content-Disposition: ASCII (others become '_'), plus filename* in UTF-8.
void attachment(web::Req &q, const string &name) {
  string ascii, pct;
  static const char *H = "0123456789ABCDEF";
  for (unsigned char c : name) {
    ascii += (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') ? (char)c : '_';
    if (isalnum(c) || strchr("-._~", c)) pct += (char)c;
    else {
      pct += '%';
      pct += H[c >> 4];
      pct += H[c & 15];
    }
  }
  q.setHeader("Content-Disposition", "attachment; filename=\"" + ascii + ".adf\"; filename*=UTF-8''" + pct + ".adf");
}

esp_err_t getImage(web::Req &q) {
  string path, name;
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Disk *d = lib.disk(q.param(0))) {
      path = S(d->path);
      name = S(d->name);
      found = d->trashed.empty();
    }
  });
  if (!found) return q.error(404, "not_found", "There's no disk " + q.param(0) + ".");
  constexpr size_t CHUNK = 32 * 1024;
  PsramBuf buf(CHUNK);
  if (!buf.p) return q.error(503, "busy", "The drive is short of memory. Try again in a moment.");
  q.setHeader("Cache-Control", "no-store");
  const media::Status st = media::status();
  // The disk in the drive: its RAM copy, with the Amiga's writes, a block at a time (the media
  // lock is taken per block, never across a send). A disk change meanwhile ends the download.
  if (st.present && !st.loading && st.path == path) {
    const uint32_t change = media::changeCount(), blocks = media::blocks();
    attachment(q, name);
    q.setHeader("X-ARD-Source", "drive");
    esp_err_t e = q.begin(200, "application/octet-stream");
    for (uint32_t b = 0; e == ESP_OK && b < blocks;) {
      uint32_t k = 0;
      for (; k < CHUNK / 512 && b < blocks; k++, b++)
        if (!media::readBlock(b, buf.p + k * 512)) return ESP_FAIL;
      if (media::changeCount() != change) return ESP_FAIL;  // the disk changed: not a whole image
      e = q.chunk((const char *)buf.p, k * 512);
    }
    return e == ESP_OK ? q.end() : e;
  }
  if (diskset::isProgramImage(path)) {
    const long size = media::programSize(path);
    if (size < 0) return q.error(404, "missing", "The firmware doesn't have this disk any more.");
    attachment(q, name);
    esp_err_t e = q.begin(200, "application/octet-stream");
    for (uint32_t off = 0; e == ESP_OK && off < (uint32_t)size;) {
      const uint32_t k = std::min<uint32_t>(CHUNK, (uint32_t)size - off);
      if (!media::readProgram(path, off, buf.p, k)) return ESP_FAIL;
      e = q.chunk((const char *)buf.p, k);
      off += k;
    }
    return e == ESP_OK ? q.end() : e;
  }
  std::unique_ptr<sdcard::Busy> busy;
  if (storepath::volumeOf(path) == Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return q.error(409, "no_card", sdcard::notIn());
  }
  FILE *f = fopen(media::fullPath(path).c_str(), "rb");
  if (!f) return q.error(404, "missing", "The disk's file isn't there.");
  attachment(q, name);
  esp_err_t e = q.begin(200, "application/octet-stream");
  for (size_t k; e == ESP_OK && (k = fread(buf.p, 1, CHUNK, f)) > 0;) e = q.chunk((const char *)buf.p, k);
  fclose(f);
  return e == ESP_OK ? q.end() : e;
}

// ------------------------------------------------------------------ POST /api/disks/import
esp_err_t postImport(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (!in["paths"].is<JsonArrayConst>() || in["paths"].size() == 0)
    return q.error(400, "invalid", "Give the files to add, as {\"paths\": [\"sd:/amiga/images/x.adf\", ...]}.");
  if (in["paths"].size() > 500) return q.error(400, "invalid", "At most 500 files at a time.");
  JsonDoc d;
  JsonArray added = d["added"].to<JsonArray>(), failed = d["failed"].to<JsonArray>();
  for (JsonVariantConst p : in["paths"].as<JsonArrayConst>()) {
    const string path = p | "";
    const Result r = libstore::importFile(path);
    if (r.ok()) {
      JsonObject o = added.add<JsonObject>();
      o["path"] = path;
      o["id"] = r.id;
    } else {
      JsonObject o = failed.add<JsonObject>();
      o["path"] = path;
      o["message"] = r.message;
    }
  }
  libstore::read([&](const Library &lib) {
    for (JsonObject o : added)
      if (const Disk *x = lib.disk(o["id"].as<const char *>())) o["name"] = S(x->name);
  });
  char b[120];
  snprintf(b, sizeof b, "Added %u disk%s to the library%s.", (unsigned)added.size(), added.size() == 1 ? "" : "s",
           failed.size() ? "; some files couldn't be added" : "");
  d["ok"] = failed.size() == 0;
  d["message"] = b;
  return q.json(200, d);
}

// ------------------------------------------------------------------ rescan (a background task)
std::mutex scanMtx;
struct Scan {
  uint32_t id = 0;
  string state = "none";  // none, running, done, cancelled, failed
  size_t done = 0, total = 0;
  string current, message, startedAt, report;  // report: the JSON of the last finished scan
  bool cancel = false;
} scan;

string isoNow() {
  if (!net::timeValid()) return "";
  const time_t t = time(nullptr);
  struct tm g;
  gmtime_r(&t, &g);
  char b[24];
  strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g);
  return b;
}

void scanJob() {
  JsonDoc d;
  {
    std::lock_guard<std::mutex> l(scanMtx);
    d["t"] = "job";
    d["id"] = scan.id;
    d["kind"] = "rescan";
    d["state"] = scan.state;
    d["done"] = scan.done;
    d["total"] = scan.total;
    d["pct"] = scan.total ? (int)(scan.done * 100 / scan.total) : (scan.state == "done" ? 100 : 0);
    d["msg"] = scan.message;
    d["name"] = scan.current;
  }
  string s;
  serializeJson(d, s);
  webws::broadcast("job", s);
}

void scanTask(void *) {
  uint32_t lastSend = 0;
  const libstore::ScanReport rep = libstore::scanStorage([&](size_t done, size_t total, const string &path) {
    bool stop;
    {
      std::lock_guard<std::mutex> l(scanMtx);
      scan.done = done;
      scan.total = total;
      scan.current = string(storepath::fileName(path));
      scan.message = "Reading " + scan.current + "…";
      stop = scan.cancel;
    }
    if (millis() - lastSend >= 250) {
      lastSend = millis();
      scanJob();
    }
    return !stop;
  });
  // The report: each file with what the catalogue and its name say about it.
  JsonDoc d;
  d["finished"] = isoNow();
  d["sd"] = rep.sd;
  d["cancelled"] = rep.cancelled;
  JsonArray found = d["found"].to<JsonArray>();
  size_t images = 0;
  for (const libstore::FoundFile &f : rep.found) {
    JsonObject o = found.add<JsonObject>();
    o["path"] = f.path;
    o["location"] = storepath::volumeName(storepath::volumeOf(f.path));
    o["bytes"] = f.bytes;
    o["image"] = f.image;
    o["readable"] = f.readable;
    o["crc32"] = f.crc32;
    o["volume"] = f.volume;
    o["dos"] = f.dos;
    if (!f.sameAs.empty()) {
      JsonObject s = o["sameAs"].to<JsonObject>();
      s["id"] = f.sameAs;
      s["name"] = f.sameAsName;
    } else {
      o["sameAs"] = nullptr;
    }
    string stem(storepath::fileName(f.path));
    if (stem.size() > 4) stem.resize(stem.size() - 4);
    suggestJson(o["suggest"].to<JsonObject>(), library::parseDiskName(stem));
    JsonArray cat = o["catalogue"].to<JsonArray>();
    if (f.image && f.readable && catalogue::present())
      for (const catalogue::Match &m : catalogue::lookup((uint32_t)strtoul(f.crc32.c_str(), nullptr, 16), 8)) {
        JsonObject c = cat.add<JsonObject>();
        c["id"] = m.title.id;
        c["name"] = m.title.name;
        c["disk"] = m.disk;
        c["of"] = m.of;
      }
    images += f.image && f.readable;
  }
  JsonArray missing = d["missing"].to<JsonArray>();
  libstore::read([&](const Library &lib) {
    for (const string &id : rep.missing)
      if (const Disk *x = lib.disk(id)) {
        JsonObject o = missing.add<JsonObject>();
        o["id"] = id;
        o["name"] = S(x->name);
        o["path"] = S(x->path);
        o["location"] = library::locationOf(x->path);
      }
  });
  string text;
  serializeJson(d, text);
  char msg[160];
  snprintf(msg, sizeof msg, "%s %u new disk image%s; %u disk%s missing.", rep.cancelled ? "Stopped: found" : "Found",
           (unsigned)images, images == 1 ? "" : "s", (unsigned)missing.size(), missing.size() == 1 ? " is" : "s are");
  {
    std::lock_guard<std::mutex> l(scanMtx);
    scan.report = std::move(text);
    scan.state = rep.cancelled ? "cancelled" : "done";
    scan.done = scan.total;
    scan.current.clear();
    scan.message = msg;
  }
  CONSOLE.printf("storage: rescan: %s\n", msg);
  scanJob();
  vTaskDelete(nullptr);
}

esp_err_t scanState(web::Req &q, int status) {
  string text;
  {
    std::lock_guard<std::mutex> l(scanMtx);
    JsonDoc d;
    d["id"] = scan.id;
    d["state"] = scan.state;
    d["done"] = scan.done;
    d["total"] = scan.total;
    d["current"] = scan.current;
    d["message"] = scan.message;
    d["started"] = scan.startedAt;
    serializeJson(d, text);
    text.pop_back();  // '}': the last report goes in as it is
    text += ",\"report\":";
    text += scan.report.empty() ? "null" : scan.report;
    text += '}';
  }
  return q.json(status, std::move(text));
}

esp_err_t postRescan(web::Req &q) {
  {
    std::lock_guard<std::mutex> l(scanMtx);
    if (scan.state != "running") {
      scan = Scan{scan.id + 1, "running", 0, 0, "", "Looking for files…", isoNow(), scan.report, false};
      if (xTaskCreatePinnedToCore(scanTask, "rescan", 6144, nullptr, 1, nullptr, 1) != pdPASS) {
        scan.state = "failed";
        scan.message = "The drive is short of memory. Try again in a moment.";
        return q.error(503, "busy", scan.message);
      }
    }
  }
  scanJob();
  return scanState(q, 202);
}

esp_err_t getRescan(web::Req &q) { return scanState(q, 200); }

esp_err_t postRescanCancel(web::Req &q) {
  {
    std::lock_guard<std::mutex> l(scanMtx);
    if (scan.state == "running") scan.cancel = true;
  }
  return scanState(q, 200);
}

// ------------------------------------------------------------------ PUT /api/storage/{vol}/file?path=
// A raw file onto a volume (at most 2 MB), e.g. a disk image copied in for a rescan. Never over
// an existing file, never into the library's own folder (/db).
esp_err_t putFile(web::Req &q) {
  Volume v;
  if (!storepath::parseVolume(q.param(0), &v))
    return refuse(q, 404, "not_found", "There's no storage called '" + q.param(0) + "'. Use internal or sd.");
  const string rel = q.query().get("path");
  const string why = storepath::checkUserPath(rel, false);
  if (!why.empty()) return refuse(q, 400, "invalid", why);
  if (v == Volume::Internal && (rel == "/db" || rel.compare(0, 4, "/db/") == 0))
    return refuse(q, 409, "system", "That is the library's own folder: files can't be written there.");
  const size_t n = q.contentLength();
  if (n > FILE_LIMIT) return refuse(q, 413, "too_large", "A file sent this way can be at most 2 MB.");
  const string path = storepath::onVolume(v, rel);
  if (storage::exists(path)) return refuse(q, 409, "exists", "There's already a file " + rel + ". Delete it first.");
  const string room = libstore::roomFor(v, n);
  if (!room.empty()) return refuse(q, 507, "no_space", room);
  storage::makeDirs(string(storepath::dirName(path)));
  std::unique_ptr<sdcard::Busy> busy;
  if (v == Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return refuse(q, 409, "no_card", sdcard::notIn());
  }
  const string part = media::fullPath(path) + ".part";
  FILE *f = fopen(part.c_str(), "wb");
  if (!f) return refuse(q, 500, "storage", "The file couldn't be created.");
  char buf[2048];
  size_t got = 0;
  int stalls = 0;
  bool ok = true;
  while (ok && got < n) {
    const int k = httpd_req_recv(q.raw(), buf, n - got < sizeof buf ? n - got : sizeof buf);
    if (k == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 3) continue;
    if (k <= 0) ok = false;
    else {
      stalls = 0;
      ok = fwrite(buf, 1, (size_t)k, f) == (size_t)k;
      got += (size_t)k;
    }
  }
  ok = fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
  ok = fclose(f) == 0 && ok;
  if (ok) ok = rename(part.c_str(), media::fullPath(path).c_str()) == 0;
  if (!ok) unlink(part.c_str());
  if (v == Volume::Sd) sdcard::noteWritten();
  if (!ok) return q.error(500, "storage", "The file couldn't be written.");
  CONSOLE.printf("storage: wrote %s (%u bytes)\n", path.c_str(), (unsigned)n);
  JsonDoc d;
  d["ok"] = true;
  d["path"] = path;
  d["bytes"] = n;
  d["message"] = string(storepath::fileName(rel)) + " is saved.";
  return q.json(201, d);
}

}  // namespace

void beginUpload() {
  web::on(HTTP_POST, "/api/disks/upload", postUpload, web::ASYNC | web::RAW_BODY);
  web::on(HTTP_POST, "/api/disks/blank", postBlank, web::ASYNC);
  web::on(HTTP_POST, "/api/disks/import", postImport, web::ASYNC);
  web::on(HTTP_GET, "/api/disks/*/image", getImage, web::ASYNC);
  web::on(HTTP_POST, "/api/storage/rescan", postRescan, web::ASYNC);
  web::on(HTTP_GET, "/api/storage/rescan", getRescan);
  web::on(HTTP_POST, "/api/storage/rescan/cancel", postRescanCancel);
  web::on(HTTP_PUT, "/api/storage/*/file", putFile, web::ASYNC | web::RAW_BODY);
}

}  // namespace api
