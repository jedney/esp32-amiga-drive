// api_catalogue.cpp - the software catalogue API (docs/web-api.md §10): status, title search,
// CRC lookup and one title. Reads only (no X-ARD needed). Each call maps the partition briefly
// (main/catalogue.*): a lookup takes a few ms, a search under 100 ms, so they run in the server
// task. While the catalogue is off every endpoint but the status answers 503 catalogue_missing.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <string>

#include "api.h"
#include "catalogue.h"
#include "web.h"

namespace api {

namespace {

using std::string;

esp_err_t missing(web::Req &q) {
  return q.error(503, "catalogue_missing", "The Amiga software catalogue isn't installed on this drive.");
}

string iso(uint32_t t) {
  time_t tt = (time_t)t;
  struct tm tm;
  gmtime_r(&tt, &tm);
  char b[32];
  strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return b;
}

void titleJson(JsonObject o, const catalogue::Title &t) {
  o["id"] = t.id;
  o["name"] = t.name;
  if (t.year) o["year"] = t.year;
  else o["year"] = nullptr;
  if (!t.publisher.empty()) o["publisher"] = t.publisher;
  else o["publisher"] = nullptr;
  o["type"] = amigadb::typeName(t.type);
}

esp_err_t getStatus(web::Req &q) {
  const catalogue::Info i = catalogue::info();
  JsonDoc d;
  d["present"] = i.present;
  if (!i.present) d["reason"] = i.reason;
  d["version"] = i.version;
  d["records"] = i.records;
  d["disks"] = i.disks;
  d["images"] = i.images;
  d["publishers"] = i.publishers;
  if (i.buildDate) d["buildDate"] = iso(i.buildDate);
  else d["buildDate"] = nullptr;
  d["bytes"] = i.bytes;
  if (i.crcOk < 0) d["crcOk"] = nullptr;
  else d["crcOk"] = i.crcOk == 1;
  JsonArray a = d["attribution"].to<JsonArray>();
  JsonObject lb = a.add<JsonObject>();
  lb["role"] = "Software catalogue";
  lb["name"] = "LaunchBox Games Database";
  lb["url"] = "https://gamesdb.launchbox-app.com/";
  JsonObject to = a.add<JsonObject>();
  to["role"] = "Disk checksums";
  to["name"] = "TOSEC";
  to["url"] = "https://www.tosecdev.org/";
  q.setHeader("Cache-Control", "no-store");
  return q.json(200, d);
}

esp_err_t getSearch(web::Req &q) {
  if (!catalogue::present()) return missing(q);
  const string text = q.query().get("q");
  long long limit = 20;
  if (q.query().has("limit") && (!q.query().getInt("limit", &limit) || limit < 1 || limit > 50))
    return q.error(400, "bad_limit", "limit must be a whole number from 1 to 50.");
  bool any = false;
  for (char c : text) any |= (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
  if (!any) return q.error(400, "bad_query", "Type part of a title to search for (letters or digits).");
  const auto list = catalogue::search(text, (size_t)limit);
  JsonDoc d;
  JsonArray a = d.to<JsonArray>();
  for (const catalogue::Title &t : list) {
    JsonObject o = a.add<JsonObject>();
    titleJson(o, t);
    o["disks"] = t.discCount;
  }
  return q.json(200, d);
}

bool parseCrc(const string &s, uint32_t *crc) {
  if (s.size() != 8) return false;
  for (char c : s)
    if (!isxdigit((unsigned char)c)) return false;
  *crc = (uint32_t)strtoul(s.c_str(), nullptr, 16);
  return true;
}

esp_err_t getLookup(web::Req &q) {
  if (!catalogue::present()) return missing(q);
  uint32_t crc;
  if (!parseCrc(q.query().get("crc"), &crc))
    return q.error(400, "bad_crc", "A disk's CRC32 is 8 hex digits, like c826cbe4.");
  JsonDoc d;
  JsonArray a = d.to<JsonArray>();
  for (const catalogue::Match &m : catalogue::lookup(crc, 32)) {
    JsonObject o = a.add<JsonObject>();
    o["id"] = m.title.id;
    o["name"] = m.title.name;
    o["disk"] = m.disk;
    o["of"] = m.of;
  }
  return q.json(200, d);
}

esp_err_t getEntry(web::Req &q) {
  if (!catalogue::present()) return missing(q);
  catalogue::Full f;
  if (!catalogue::entry(q.param(0), &f))
    return q.error(404, "not_found", "There's no title with the ID '" + q.param(0) + "' in the catalogue.");
  JsonDoc d;
  titleJson(d.to<JsonObject>(), f.title);
  if (!f.url.empty()) d["url"] = f.url;
  else d["url"] = nullptr;
  JsonArray ds = d["disks"].to<JsonArray>();
  for (const amigadb::Disk &x : f.disks) {
    JsonObject o = ds.add<JsonObject>();
    char crc[9];
    snprintf(crc, sizeof crc, "%08lx", (unsigned long)x.crc);
    o["crc"] = crc;
    o["disk"] = x.disk;
    o["of"] = x.of;
  }
  JsonArray im = d["images"].to<JsonArray>();
  for (const amigadb::Image &x : f.images) {
    JsonObject o = im.add<JsonObject>();
    o["kind"] = amigadb::imageKindName(x.kind);
    o["region"] = amigadb::regionCode(x.region);
    o["regionName"] = amigadb::regionName(x.region);
    o["file"] = x.file;
    o["url"] = string(amigadb::IMAGE_BASE_URL) + x.file;
  }
  return q.json(200, d);
}

}  // namespace

void beginCatalogue() {
  web::on(HTTP_GET, "/api/catalogue", getStatus);
  // A search reads up to ~740 KB of keys: ~50 ms of CPU, which catalogue::search runs at the main
  // loop's priority itself (the mapping makes flash writers wait meanwhile, as at the server's
  // priority). Not web::MAIN_PRIO: the whole route at that priority took 20-40 ms longer (0.143).
  web::on(HTTP_GET, "/api/catalogue/search", getSearch);
  web::on(HTTP_GET, "/api/catalogue/lookup", getLookup);
  web::on(HTTP_GET, "/api/catalogue/entry/*", getEntry);
}

}  // namespace api
