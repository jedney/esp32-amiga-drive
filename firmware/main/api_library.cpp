// api_library.cpp - the library API: disks, collections, the Trashcan, disks.txt import and
// export, stats; the `library` state provider and the Trashcan page. See docs/web-api.md §8.
//
// Reads take the library lock briefly in the server task (no file I/O). Every change appends to
// the journal, so those routes are ASYNC (a web worker), as are the ones that read files.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "AdfDir.h"
#include "api.h"
#include "app.h"
#include "catalogue.h"
#include "label_store.h"
#include "library_store.h"
#include "media.h"
#include "web.h"
#include "web_ws.h"
#include "webui.h"

namespace api {

namespace {

using library::Collection;
using library::Disk;
using library::Err;
using library::Kind;
using library::Library;
using library::Result;
using std::string;

string S(const library::Str &s) { return string(s.data(), s.size()); }

esp_err_t fail(web::Req &q, const Result &r) {
  switch (r.err) {
    case Err::NotFound: return q.error(404, "not_found", r.message);
    case Err::Conflict: return q.error(409, "conflict", r.message);
    case Err::InUse: return q.error(409, "in_drive", r.message);
    case Err::System: return q.error(409, "system", r.message);
    case Err::Storage: return q.error(500, "storage", r.message);
    case Err::Locked: return q.error(503, "locked", r.message);
    default: return q.error(400, "invalid", r.message);
  }
}

// What the drive holds now, taken before the library lock (media's lock comes second).
struct Now {
  string path, setId;
  bool present;
};
Now driveNow() {
  const media::Status s = media::status();
  return {s.path, s.setId, s.present || s.loading};
}

void diskJson(JsonObject o, const Disk &d, const Library &lib, const Now &now, bool full) {
  o["id"] = S(d.id);
  o["name"] = S(d.name);
  o["title"] = S(d.title);
  o["path"] = S(d.path);
  o["location"] = library::locationOf(d.path);
  o["bytes"] = d.bytes;
  o["hd"] = d.hd;
  o["crc32"] = S(d.crc32);
  o["sha1"] = S(d.sha1);
  o["volume"] = S(d.volume);
  o["dos"] = S(d.dos);
  o["readOnly"] = d.readOnly || d.system;
  o["system"] = d.system;
  o["publisher"] = S(d.publisher);
  if (d.year) o["year"] = d.year;
  else o["year"] = nullptr;
  if (!d.catalogue.empty()) {
    JsonObject c = o["catalogue"].to<JsonObject>();
    c["id"] = S(d.catalogue);
    c["disk"] = d.catalogueDisk;
    c["of"] = d.catalogueOf;
  } else {
    o["catalogue"] = nullptr;
  }
  o["catalogueNone"] = d.catalogueNone;
  o["added"] = S(d.added);
  o["updated"] = S(d.updated);
  if (!d.trashed.empty()) o["trashed"] = S(d.trashed);
  o["missing"] = libstore::missing(d);
  o["inserted"] = now.present && now.path == S(d.path) && d.trashed.empty();
  const auto using_ = lib.collectionsUsing(d.id);
  o["inSets"] = (int)using_.size();
  JsonArray k = o["keywords"].to<JsonArray>();
  for (const library::Str &w : d.keywords) k.add(S(w));
  if (full) {
    o["notes"] = S(d.notes);
    o["label"] = S(d.label);
    JsonArray cs = o["collections"].to<JsonArray>();
    for (const Collection *c : using_) {
      JsonObject x = cs.add<JsonObject>();
      x["id"] = S(c->id);
      x["name"] = S(c->name);
      x["label"] = !c->label.empty();
      x["labelEtag"] = labels::etagOf(*c);
    }
  }
}

void collJson(JsonObject o, const Collection &c, const Library &lib, const Now &now, bool full) {
  o["id"] = S(c.id);
  o["name"] = S(c.name);
  o["title"] = S(c.title);
  o["notes"] = S(c.notes);
  JsonArray ds = o["disks"].to<JsonArray>();
  for (const library::Str &id : c.disks) ds.add(S(id));
  o["count"] = (int)c.disks.size();
  o["label"] = !c.label.empty();
  o["labelEtag"] = labels::etagOf(c);
  o["order"] = c.order;
  if (!c.catalogueId.empty()) o["catalogueId"] = S(c.catalogueId);
  else o["catalogueId"] = nullptr;
  o["added"] = S(c.added);
  o["updated"] = S(c.updated);
  o["lastInserted"] = S(c.lastInserted);
  if (!c.trashed.empty()) o["trashed"] = S(c.trashed);
  o["blocked"] = c.trashed.empty() ? lib.blockedReason(c) : "";
  o["inserted"] = !now.setId.empty() && now.setId == S(c.id);
  int missing = 0;
  for (const library::Str &id : c.disks)
    if (const Disk *d = lib.disk(id)) missing += libstore::missing(*d);
  o["missing"] = missing;
  if (full) {
    JsonArray list = o["diskList"].to<JsonArray>();
    for (const library::Str &id : c.disks) {
      JsonObject x = list.add<JsonObject>();
      x["id"] = S(id);
      if (const Disk *d = lib.disk(id)) {
        x["name"] = S(d->name);
        x["path"] = S(d->path);
        x["volume"] = S(d->volume);
        x["readOnly"] = d->readOnly || d->system;
        x["missing"] = libstore::missing(*d);
        x["trashed"] = !d->trashed.empty();
      } else {
        x["name"] = "(no such disk)";
        x["missing"] = true;
      }
    }
  }
}

// ------------------------------------------------------------------ disks

// Catalogue titles' names by ID, for lists: the catalogue doesn't change while the drive runs, so
// each ID is looked up once (at most 4096 kept).
std::mutex catNameMtx;
std::map<string, string> catNames;
string catalogueName(const string &id) {
  if (id.empty()) return "";
  {
    std::lock_guard<std::mutex> l(catNameMtx);
    const auto it = catNames.find(id);
    if (it != catNames.end()) return it->second;
  }
  catalogue::Title t;
  const string name = catalogue::title(id, &t) ? t.name : "";
  std::lock_guard<std::mutex> l(catNameMtx);
  if (catNames.size() < 4096) catNames[id] = name;
  return name;
}

int tri(const webutil::Query &q, const char *k) {
  if (!q.has(k)) return -1;
  const string v = q.get(k);
  return v == "1" || v == "true" || v == "yes" ? 1 : 0;
}

// ASYNC: the whole list can be large, so it is sent in pieces, taking the lock per piece.
esp_err_t getDisks(web::Req &q) {
  const webutil::Query &qs = q.query();
  library::Filter f;
  const string loc = qs.get("location");
  if (loc == "internal") f.location = library::Filter::Location::Internal;
  else if (loc == "sd") f.location = library::Filter::Location::Sd;
  else if (loc == "program") f.location = library::Filter::Location::Program;
  else if (!loc.empty()) return q.error(400, "invalid", "location is internal, sd or program.");
  f.hd = tri(qs, "hd");
  f.readOnly = tri(qs, "readOnly");
  f.missing = tri(qs, "missing");
  f.unassigned = tri(qs, "unassigned") == 1;
  const string crc = qs.get("crc32");
  long long bytes = -1;
  if (qs.has("bytes") && !qs.getInt("bytes", &bytes)) return q.error(400, "invalid", "bytes must be a number.");
  const Now now = driveNow();
  std::vector<string> ids;
  uint32_t rev = 0;
  libstore::read([&](const Library &lib) {
    rev = libstore::rev();
    ids = lib.search(qs.get("q"), f, [](const Disk &d) { return libstore::missing(d); });
    if (!crc.empty() || bytes >= 0) {
      std::vector<string> keep;
      for (const string &id : ids) {
        const Disk *d = lib.disk(id);
        if (!crc.empty() && !library::iequals(d->crc32, crc)) continue;
        if (bytes >= 0 && d->bytes != (uint64_t)bytes) continue;
        keep.push_back(id);
      }
      ids.swap(keep);
    }
  });
  q.setHeader("Cache-Control", "no-store");
  q.begin(200, "application/json");
  string head = "{\"rev\":" + std::to_string(rev) + ",\"count\":" + std::to_string(ids.size()) + ",\"disks\":[";
  if (q.chunk(head.data(), head.size()) != ESP_OK) return ESP_FAIL;
  bool first = true;
  const bool cat = catalogue::present();
  for (size_t i = 0; i < ids.size(); i += 20) {
    std::vector<JsonDoc> docs;
    docs.reserve(20);
    libstore::read([&](const Library &lib) {
      for (size_t k = i; k < ids.size() && k < i + 20; k++) {
        const Disk *d = lib.disk(ids[k]);
        if (!d) continue;  // purged meanwhile
        docs.emplace_back();
        diskJson(docs.back().to<JsonObject>(), *d, lib, now, false);
      }
    });
    string part;
    for (JsonDoc &doc : docs) {
      // The linked title's name, so a list can show and search it (after the library lock).
      if (cat && doc["catalogue"].is<JsonObject>()) {
        const string name = catalogueName(doc["catalogue"]["id"] | "");
        if (!name.empty()) doc["catalogue"]["name"] = name;
      }
      if (!first) part += ',';
      first = false;
      string one;
      serializeJson(doc, one);  // serializeJson replaces a string's contents: append it
      part += one;
    }
    webutil::sanitizeUtf8(&part);
    if (q.chunk(part.data(), part.size()) != ESP_OK) return ESP_FAIL;
  }
  q.chunk("]}", 2);
  return q.end();
}

// The catalogue title of an ID, as {id, name, type, year, publisher}, plus disk/of when given.
void catalogueTitle(JsonObject o, const catalogue::Title &t) {
  o["id"] = t.id;
  o["name"] = t.name;
  o["type"] = amigadb::typeName(t.type);
  if (t.year) o["year"] = t.year;
  else o["year"] = nullptr;
  if (!t.publisher.empty()) o["publisher"] = t.publisher;
  else o["publisher"] = nullptr;
}

// A full disk record (after the library lock is released: this maps the catalogue): the link
// resolved to the title, or, with no link, the titles its CRC32 matches as candidates.
void resolveDisk(JsonDocument &d) {
  if (!catalogue::present()) return;
  if (d["catalogue"].is<JsonObject>()) {
    const string id = d["catalogue"]["id"] | "";
    const int disk = d["catalogue"]["disk"] | 0, of = d["catalogue"]["of"] | 0;
    catalogue::Title t;
    if (!catalogue::title(id, &t)) return;  // an ID the catalogue doesn't know: kept as it is
    JsonObject c = d["catalogue"].to<JsonObject>();
    catalogueTitle(c, t);
    c["disk"] = disk;
    c["of"] = of;
    return;
  }
  const string crc = d["crc32"] | "";
  if (crc.size() != 8) return;
  JsonArray a = d["candidates"].to<JsonArray>();
  for (const catalogue::Match &m : catalogue::lookup((uint32_t)strtoul(crc.c_str(), nullptr, 16), 16)) {
    JsonObject o = a.add<JsonObject>();
    catalogueTitle(o, m.title);
    o["disk"] = m.disk;
    o["of"] = m.of;
  }
}

void resolveCollection(JsonDocument &d) {
  const string id = d["catalogueId"] | "";
  catalogue::Title t;
  if (id.empty() || !catalogue::present() || !catalogue::title(id, &t)) return;
  catalogueTitle(d["catalogue"].to<JsonObject>(), t);
}

esp_err_t getDisk(web::Req &q) {
  const Now now = driveNow();
  JsonDoc d;
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Disk *x = lib.disk(q.param(0))) {
      diskJson(d.to<JsonObject>(), *x, lib, now, true);
      found = true;
    }
  });
  if (!found) return q.error(404, "not_found", "There's no disk " + q.param(0) + ".");
  resolveDisk(d);
  return q.json(200, d);
}

// Copies the JSON value of `key` into a string field, if present. False (and the error sent)
// for a wrong type.
bool takeString(web::Req &q, JsonObjectConst in, const char *key, library::Str &out, const char *what) {
  JsonVariantConst v = in[key];
  if (v.isNull()) return true;
  if (!v.is<const char *>()) {
    q.error(400, "invalid", string(what) + " must be text.");
    return false;
  }
  out.assign(v.as<const char *>());
  return true;
}

bool takeList(web::Req &q, JsonObjectConst in, const char *key, library::Vec<library::Str> &out, const char *what) {
  JsonVariantConst v = in[key];
  if (v.isNull()) return true;
  if (!v.is<JsonArrayConst>()) {
    q.error(400, "invalid", string(what) + " must be a list.");
    return false;
  }
  out.clear();
  for (JsonVariantConst x : v.as<JsonArrayConst>()) {
    if (!x.is<const char *>()) {
      q.error(400, "invalid", string(what) + " must be a list of text.");
      return false;
    }
    out.emplace_back(x.as<const char *>());
  }
  return true;
}

esp_err_t replyDisk(web::Req &q, const string &id, int status = 200) {
  const Now now = driveNow();
  JsonDoc d;
  libstore::read([&](const Library &lib) {
    if (const Disk *x = lib.disk(id)) diskJson(d.to<JsonObject>(), *x, lib, now, true);
  });
  resolveDisk(d);
  return q.json(status, d);
}

// A disk's catalogue link from a request: null clears it (and stops the drive recognising the
// disk again); {id, disk, of} sets it. An ID the catalogue (when installed) doesn't know is refused.
bool takeCatalogue(web::Req &q, JsonVariantConst v, Disk &d) {
  if (v.isNull()) {
    d.catalogue.clear();
    d.catalogueNone = true;
    return true;
  }
  if (!v.is<JsonObjectConst>() || !v["id"].is<const char *>()) {
    q.error(400, "invalid", "catalogue must be null or {\"id\": \"...\", \"disk\": 1, \"of\": 2}.");
    return false;
  }
  const string id = v["id"].as<const char *>();
  const string why = Library::checkCatalogueId(id);
  if (!why.empty()) {
    q.error(400, "invalid", why);
    return false;
  }
  if (!v["disk"].is<int>() || (!v["of"].isNull() && !v["of"].is<int>())) {
    q.error(400, "invalid", "The catalogue disk number (and number of disks) must be numbers.");
    return false;
  }
  catalogue::Title t;
  if (catalogue::present() && !catalogue::title(id, &t)) {
    q.error(400, "invalid", "There's no title with the ID '" + id + "' in the catalogue.");
    return false;
  }
  d.catalogue.assign(id);
  d.catalogueDisk = v["disk"].as<int>();
  d.catalogueOf = v["of"] | 0;
  return true;
}

// ASYNC (journal).
esp_err_t patchDisk(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  JsonObjectConst o = in.as<JsonObjectConst>();
  static const char *const KEYS[] = {"name", "title", "notes", "keywords", "readOnly", "publisher", "year", "catalogue"};
  bool hasYear = false, hasCatalogue = false;
  for (JsonPairConst kv : o) {
    bool ok = false;
    for (const char *k : KEYS) ok |= strcmp(kv.key().c_str(), k) == 0;
    if (!ok) return q.error(400, "invalid", string("A disk has no setting called '") + kv.key().c_str() + "' that can be changed here.");
    hasYear |= strcmp(kv.key().c_str(), "year") == 0;
    hasCatalogue |= strcmp(kv.key().c_str(), "catalogue") == 0;
  }
  Disk d;
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Disk *x = lib.disk(q.param(0))) {
      d = *x;
      found = true;
    }
  });
  if (!found) return q.error(404, "not_found", "There's no disk " + q.param(0) + ".");
  if (!takeString(q, o, "name", d.name, "The name") || !takeString(q, o, "title", d.title, "The title") ||
      !takeString(q, o, "notes", d.notes, "Notes") || !takeString(q, o, "publisher", d.publisher, "The publisher") ||
      !takeList(q, o, "keywords", d.keywords, "Keywords"))
    return ESP_OK;
  if (!o["readOnly"].isNull()) {
    if (!o["readOnly"].is<bool>()) return q.error(400, "invalid", "readOnly must be true or false.");
    const bool ro = o["readOnly"];
    if (d.system && !ro) return q.error(409, "system", "System disks are part of the firmware: they are always write-protected.");
    d.readOnly = ro;
  }
  if (o["year"].is<int>()) d.year = o["year"];
  else if (!o["year"].isNull()) return q.error(400, "invalid", "The year must be a number.");
  else if (hasYear) d.year = 0;  // null: unknown
  if (hasCatalogue && !takeCatalogue(q, o["catalogue"], d)) return ESP_OK;
  const Result r = libstore::putDisk(d);
  if (!r.ok()) return fail(q, r);
  return replyDisk(q, r.id);
}

esp_err_t okReply(web::Req &q, const string &message, const string &id = "") {
  JsonDoc d;
  d["ok"] = true;
  d["message"] = message;
  if (!id.empty()) d["id"] = id;
  return q.json(200, d);
}

string diskName(const string &id) {
  string n = id;
  libstore::read([&](const Library &lib) {
    if (const Disk *d = lib.disk(id)) n = S(d->name);
  });
  return n;
}

string collName(const string &id) {
  string n = id;
  libstore::read([&](const Library &lib) {
    if (const Collection *c = lib.collection(id)) n = S(c->name);
  });
  return n;
}

// ASYNC (moves or deletes the file).
esp_err_t deleteDisk(web::Req &q) {
  const string id = q.param(0);
  const bool permanent = q.query().get("permanent") == "1";
  const string name = diskName(id);
  const Result r = permanent ? libstore::purge(Kind::Disk, id) : libstore::trash(Kind::Disk, id);
  if (!r.ok()) return fail(q, r);
  return okReply(q, permanent ? name + " is deleted." : name + " is in the Trashcan.", id);
}

bool readFileBlock(void *ctx, uint32_t block, uint8_t *buf) {
  FILE *f = (FILE *)ctx;
  return fseek(f, (long)block * 512, SEEK_SET) == 0 && fread(buf, 1, 512, f) == 512;
}
struct ProgramCtx {
  string path;
};
bool readProgramBlock(void *ctx, uint32_t block, uint8_t *buf) {
  return media::readProgram(((ProgramCtx *)ctx)->path, block * 512, buf, 512);
}
bool readDriveBlock(void *, uint32_t block, uint8_t *buf) { return media::readBlock(block, buf); }

const char *kindName(adfdir::Entry::Kind k) {
  switch (k) {
    case adfdir::Entry::File: return "file";
    case adfdir::Entry::Dir: return "dir";
    case adfdir::Entry::Link: return "link";
    default: return "other";
  }
}

// ASYNC: reads the image file (never under the media lock). The disk in the drive is read from
// its RAM copy instead, so unsaved changes show.
esp_err_t getDiskDir(web::Req &q) {
  string path;
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Disk *d = lib.disk(q.param(0))) {
      path = S(d->path);
      found = d->trashed.empty();
    }
  });
  if (!found) return q.error(404, "not_found", "There's no disk " + q.param(0) + ".");
  const media::Status st = media::status();
  JsonDoc d;
  d["id"] = q.param(0);
  d["path"] = path;
  adfdir::Info info;
  uint32_t blocks = 0;
  if (st.present && st.path == path) {
    d["fromDrive"] = true;
    blocks = media::blocks();
    info = adfdir::read(readDriveBlock, nullptr, blocks);
  } else if (diskset::isProgramImage(path)) {
    ProgramCtx ctx{path};
    const long size = media::programSize(path);
    if (size < 0) return q.error(404, "missing", "The firmware doesn't have this disk any more.");
    blocks = (uint32_t)size / 512;
    info = adfdir::read(readProgramBlock, &ctx, blocks);
  } else {
    FILE *f = path[0] == '/' ? fopen(media::fullPath(path).c_str(), "rb") : nullptr;
    if (!f) return q.error(404, "missing", "The disk's file isn't there.");
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    blocks = size > 0 ? (uint32_t)size / 512 : 0;
    info = adfdir::read(readFileBlock, f, blocks);
    fclose(f);
  }
  if (!d["fromDrive"].is<bool>()) d["fromDrive"] = false;
  d["hd"] = blocks == 3520;
  d["dos"] = info.dos ? adfdir::dosTypeName(info.dosFlags) : "";
  d["ok"] = info.ok;
  if (!info.ok) d["error"] = info.error;
  d["volume"] = adfdir::latin1ToUtf8(info.volume);
  d["totalBlocks"] = blocks;
  d["bitmapValid"] = info.bitmapValid;
  d["freeBlocks"] = info.freeBlocks;
  d["badBlocks"] = info.badBlocks;
  JsonArray arr = d["entries"].to<JsonArray>();
  for (const adfdir::Entry &e : info.entries) {
    JsonObject o = arr.add<JsonObject>();
    o["name"] = adfdir::latin1ToUtf8(e.name);
    o["kind"] = kindName(e.kind);
    o["size"] = e.size;
    o["bad"] = e.badChecksum;
  }
  return q.json(200, d);
}

esp_err_t postDiskInsert(web::Req &q) {
  string err;
  if (!libstore::insertDisk(q.param(0), &err)) return q.error(err.find("There's no disk") == 0 ? 404 : 400, err.find("There's no disk") == 0 ? "not_found" : "invalid", err);
  return okReply(q, "Changing disks.");
}

// ------------------------------------------------------------------ collections

esp_err_t getCollections(web::Req &q) {
  const Now now = driveNow();
  JsonDoc d;
  libstore::read([&](const Library &lib) {
    d["rev"] = libstore::rev();
    d["current"] = now.setId;
    JsonArray arr = d["collections"].to<JsonArray>();
    for (const string &id : lib.searchCollections(q.query().get("q")))
      if (const Collection *c = lib.collection(id)) collJson(arr.add<JsonObject>(), *c, lib, now, false);
  });
  return q.json(200, d);
}

esp_err_t replyCollection(web::Req &q, const string &id, int status = 200, int copied = 0) {
  const Now now = driveNow();
  JsonDoc d;
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Collection *c = lib.collection(id)) {
      collJson(d.to<JsonObject>(), *c, lib, now, true);
      found = true;
    }
  });
  if (!found) return q.error(404, "not_found", "There's no collection " + id + ".");
  resolveCollection(d);
  d["copied"] = copied;
  return q.json(status, d);
}

esp_err_t getCollection(web::Req &q) { return replyCollection(q, q.param(0)); }

// Fills a collection from a request body (POST: all fields; PATCH: those given).
bool takeCollection(web::Req &q, JsonObjectConst o, Collection &c) {
  static const char *const KEYS[] = {"name", "title", "notes", "disks", "cover", "order", "catalogueId"};
  for (JsonPairConst kv : o) {
    bool ok = false;
    for (const char *k : KEYS) ok |= strcmp(kv.key().c_str(), k) == 0;
    if (!ok) {
      q.error(400, "invalid", string("A collection has no setting called '") + kv.key().c_str() + "' that can be changed here.");
      return false;
    }
  }
  if (!takeString(q, o, "name", c.name, "The name") || !takeString(q, o, "title", c.title, "The title") ||
      !takeString(q, o, "notes", c.notes, "Notes") || !takeString(q, o, "cover", c.cover, "The cover") ||
      !takeList(q, o, "disks", c.disks, "The disks"))
    return false;
  if (!o["order"].isNull()) {
    if (!o["order"].is<int>()) {
      q.error(400, "invalid", "order must be a number.");
      return false;
    }
    c.order = o["order"];
  }
  // catalogueId: the title the collection holds; null clears it.
  bool hasCat = false;
  for (JsonPairConst kv : o) hasCat |= strcmp(kv.key().c_str(), "catalogueId") == 0;
  if (hasCat) {
    JsonVariantConst v = o["catalogueId"];
    if (v.isNull()) {
      c.catalogueId.clear();
    } else {
      if (!v.is<const char *>()) {
        q.error(400, "invalid", "catalogueId must be a catalogue title's ID (text), or null.");
        return false;
      }
      const string id = v.as<const char *>();
      const string why = Library::checkCatalogueId(id);
      if (!why.empty()) {
        q.error(400, "invalid", why);
        return false;
      }
      catalogue::Title t;
      if (catalogue::present() && !catalogue::title(id, &t)) {
        q.error(400, "invalid", "There's no title with the ID '" + id + "' in the catalogue.");
        return false;
      }
      c.catalogueId.assign(id);
    }
  }
  return true;
}

// ASYNC (journal).
esp_err_t postCollection(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  Collection c;
  if (!takeCollection(q, in.as<JsonObjectConst>(), c)) return ESP_OK;
  int copied = 0;
  const Result r = libstore::putCollection(c, &copied);
  if (!r.ok()) return fail(q, r);
  return replyCollection(q, r.id, 201, copied);
}

esp_err_t patchCollection(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  Collection c;
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Collection *x = lib.collection(q.param(0))) {
      c = *x;
      found = true;
    }
  });
  if (!found) return q.error(404, "not_found", "There's no collection " + q.param(0) + ".");
  if (!takeCollection(q, in.as<JsonObjectConst>(), c)) return ESP_OK;
  int copied = 0;
  const Result r = libstore::putCollection(c, &copied);
  if (!r.ok()) return fail(q, r);
  return replyCollection(q, r.id, 200, copied);
}

esp_err_t deleteCollection(web::Req &q) {
  const string id = q.param(0);
  const bool permanent = q.query().get("permanent") == "1";
  const string name = collName(id);
  const bool inDrive = media::currentSetId() == id;
  const Result r = permanent ? libstore::purge(Kind::Collection, id) : libstore::trash(Kind::Collection, id);
  if (!r.ok()) return fail(q, r);
  JsonDoc d;
  d["ok"] = true;
  d["id"] = id;
  d["ejected"] = inDrive;
  d["message"] = (permanent ? name + " is deleted." : name + " is in the Trashcan.") + (inDrive ? " It was in the drive, so the drive is now empty." : "");
  return q.json(200, d);
}

esp_err_t postCollectionInsert(web::Req &q) {
  JsonDoc in;
  int disk = 0;
  if (q.contentLength() > 0) {
    if (!q.jsonBody(in)) return ESP_OK;
    disk = in["disk"] | 0;
  }
  string blocked;
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Collection *c = lib.collection(q.param(0))) {
      found = c->trashed.empty();
      blocked = found ? lib.blockedReason(*c) : "";
    }
  });
  if (!found) return q.error(404, "not_found", "There's no collection " + q.param(0) + ".");
  if (!blocked.empty()) return q.error(409, "blocked", blocked);
  string err;
  if (!libstore::insertCollection(q.param(0), disk, &err)) return q.error(400, "invalid", err);
  return okReply(q, "Changing disks.");
}

// ASYNC (journal).
esp_err_t postReorder(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (!in["ids"].is<JsonArrayConst>()) return q.error(400, "invalid", "Give the collection ids in order, as a list.");
  std::vector<string> ids;
  for (JsonVariantConst v : in["ids"].as<JsonArrayConst>()) ids.push_back(v | "");
  const Result r = libstore::reorder(ids);
  if (!r.ok()) return fail(q, r);
  return getCollections(q);
}

// ------------------------------------------------------------------ Trashcan

// ASYNC: the size of each trashed file.
esp_err_t getTrash(web::Req &q) {
  const uint64_t bytes = libstore::trashBytes();
  const Now now = driveNow();
  JsonDoc d;
  libstore::read([&](const Library &lib) {
    JsonArray ds = d["disks"].to<JsonArray>();
    for (const Disk *x : lib.disks(true)) diskJson(ds.add<JsonObject>(), *x, lib, now, false);
    JsonArray cs = d["collections"].to<JsonArray>();
    for (const Collection *x : lib.collections(true)) collJson(cs.add<JsonObject>(), *x, lib, now, false);
    d["count"] = ds.size() + cs.size();
  });
  d["bytes"] = bytes;
  return q.json(200, d);
}

esp_err_t postRestore(web::Req &q) {
  Kind k;
  if (!library::parseKind(q.param(0), &k) || k == Kind::Tag) return q.error(404, "not_found", "Only disks and collections are kept in the Trashcan.");
  const Result r = libstore::restore(k, q.param(1));
  if (!r.ok()) return fail(q, r);
  const string name = k == Kind::Disk ? diskName(q.param(1)) : collName(q.param(1));
  return okReply(q, name + " is back.", q.param(1));
}

esp_err_t postEmpty(web::Req &q) {
  libstore::EmptyReport rep;
  const Result r = libstore::emptyTrash(&rep);
  JsonDoc d;
  d["ok"] = r.ok();
  d["message"] = r.message;
  d["disks"] = rep.disks;
  d["collections"] = rep.collections;
  d["bytes"] = rep.bytes;
  JsonArray p = d["problems"].to<JsonArray>();
  for (const string &x : rep.problems) p.add(x);
  return q.json(200, d);
}

// ------------------------------------------------------------------ import, export, stats

esp_err_t getExport(web::Req &q) {
  const string text = libstore::exportText();
  q.setHeader("Cache-Control", "no-store");
  q.setHeader("Content-Disposition", "attachment; filename=\"disks.txt\"");
  return q.send(200, "text/plain; charset=utf-8", text.data(), text.size());
}

// ASYNC (journal).
esp_err_t postImport(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (!in["text"].is<const char *>()) return q.error(400, "invalid", "Send the disks.txt text as {\"text\": \"...\"}.");
  const library::ImportReport rep = libstore::importText(in["text"].as<const char *>());
  JsonDoc d;
  d["ok"] = true;
  d["disksAdded"] = rep.disksAdded;
  d["collectionsAdded"] = rep.collectionsAdded;
  d["collectionsUpdated"] = rep.collectionsUpdated;
  d["collectionsUnchanged"] = rep.collectionsUnchanged;
  JsonArray w = d["warnings"].to<JsonArray>();
  for (const string &x : rep.warnings) w.add(x);
  char b[160];
  snprintf(b, sizeof b, "Imported: %d new collection%s, %d updated, %d unchanged; %d new disk%s.", rep.collectionsAdded,
           rep.collectionsAdded == 1 ? "" : "s", rep.collectionsUpdated, rep.collectionsUnchanged, rep.disksAdded,
           rep.disksAdded == 1 ? "" : "s");
  d["message"] = b;
  return q.json(200, d);
}

esp_err_t getStats(web::Req &q) {
  const libstore::Stats s = libstore::stats();
  JsonDoc d;
  d["rev"] = libstore::rev();
  d["disks"] = s.disks;
  d["collections"] = s.collections;
  d["tags"] = s.tags;
  JsonObject t = d["trash"].to<JsonObject>();
  t["disks"] = s.trashDisks;
  t["collections"] = s.trashCollections;
  JsonObject j = d["journal"].to<JsonObject>();
  j["bytes"] = s.journalBytes;
  j["liveBytes"] = s.liveBytes;
  j["linesAtBoot"] = s.journalLines;
  j["skippedAtBoot"] = s.skippedLines;
  j["compactions"] = s.compactions;
  if (s.lastCompaction.empty()) j["lastCompaction"] = nullptr;
  else j["lastCompaction"] = s.lastCompaction;
  d["saved"] = s.saved;
  d["problem"] = s.problem;
  d["pendingChecks"] = s.pendingChecks;
  return q.json(200, d);
}

void libraryState(JsonObject o) {
  const libstore::Counts c = libstore::counts();
  o["rev"] = c.rev;
  o["disks"] = c.disks;
  o["collections"] = c.collections;
  o["trash"] = c.trashDisks + c.trashCollections;
}

}  // namespace

bool diskRecord(const std::string &id, JsonDocument &out) {
  const Now now = driveNow();
  bool found = false;
  libstore::read([&](const Library &lib) {
    if (const Disk *x = lib.disk(id)) {
      diskJson(out.to<JsonObject>(), *x, lib, now, true);
      found = true;
    }
  });
  if (found) resolveDisk(out);
  return found;
}

void beginLibrary() {
  web::on(HTTP_GET, "/api/disks", getDisks, web::ASYNC);
  web::on(HTTP_GET, "/api/disks/*", getDisk);
  web::on(HTTP_PATCH, "/api/disks/*", patchDisk, web::ASYNC);
  web::on(HTTP_DELETE, "/api/disks/*", deleteDisk, web::ASYNC);
  web::on(HTTP_GET, "/api/disks/*/dir", getDiskDir, web::ASYNC);
  web::on(HTTP_POST, "/api/disks/*/insert", postDiskInsert);
  web::on(HTTP_GET, "/api/collections", getCollections);
  web::on(HTTP_POST, "/api/collections", postCollection, web::ASYNC);
  web::on(HTTP_POST, "/api/collections/reorder", postReorder, web::ASYNC);
  web::on(HTTP_GET, "/api/collections/*", getCollection);
  web::on(HTTP_PATCH, "/api/collections/*", patchCollection, web::ASYNC);
  web::on(HTTP_DELETE, "/api/collections/*", deleteCollection, web::ASYNC);
  web::on(HTTP_POST, "/api/collections/*/insert", postCollectionInsert);
  web::on(HTTP_GET, "/api/trash", getTrash, web::ASYNC);
  web::on(HTTP_POST, "/api/trash/empty", postEmpty, web::ASYNC);
  web::on(HTTP_POST, "/api/trash/*/*/restore", postRestore, web::ASYNC);
  web::on(HTTP_GET, "/api/library/export", getExport);
  web::on(HTTP_POST, "/api/library/import", postImport, web::ASYNC);
  web::on(HTTP_GET, "/api/library/stats", getStats);
  state::provide("library", libraryState);
  webui::addPage({"library", "Library", "All your disk images. Add new ones by dragging them here.", "disk",
                  "pages/library.js", 20, nullptr});
  webui::addPage({"collections", "Collections", "Groups of disks that belong together, like the disks of one game or program.",
                  "drawer", "pages/collections.js", 30, nullptr});
  webui::addPage({"trash", "Trashcan", "Disks and collections you deleted. Put them back, or empty it to free space.",
                  "trashcan", "pages/trash.js", 85, nullptr});
}

}  // namespace api
