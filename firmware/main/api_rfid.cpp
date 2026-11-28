// api_rfid.cpp - the RFID API: the reader's state, the tags linked to collections, simulation;
// the `rfid` state provider and the RFID Tags page. See docs/web-api.md.
//
// Changes append to the library's journal, so those routes are ASYNC (a web worker).
#include <string>

#include "api.h"
#include "library_store.h"
#include "rfid.h"
#include "web.h"
#include "web_ws.h"
#include "webui.h"

namespace api {

namespace {

using library::Err;
using library::Result;
using std::string;

string S(const library::Str &s) { return string(s.data(), s.size()); }

esp_err_t fail(web::Req &q, const Result &r) {
  switch (r.err) {
    case Err::NotFound: return q.error(404, "not_found", r.message);
    case Err::Conflict: return q.error(409, "conflict", r.message);
    case Err::Storage: return q.error(500, "storage", r.message);
    case Err::Locked: return q.error(503, "locked", r.message);
    default: return q.error(400, "invalid", r.message);
  }
}

void tagJson(const library::Library &lib, const library::Tag &t, JsonObject o) {
  o["uid"] = S(t.uid);
  o["coll"] = S(t.coll);
  o["disk"] = t.disk;
  o["nickname"] = S(t.nickname);
  o["lastSeen"] = S(t.lastSeen);
  const library::Collection *c = lib.collection(t.coll);
  o["collName"] = c ? S(c->name) : "";
  o["of"] = c ? (int)c->disks.size() : 0;
  o["trashed"] = c && !c->trashed.empty();
}

esp_err_t getRfid(web::Req &q) {
  JsonDoc d;
  rfid::state(d.to<JsonObject>());
  return q.json(200, d);
}

// ?coll=<id>: only that collection's tags.
esp_err_t getTags(web::Req &q) {
  const string coll = q.query().get("coll");
  JsonDoc d;
  JsonArray arr = d["tags"].to<JsonArray>();
  libstore::read([&](const library::Library &lib) {
    for (const library::Tag *t : lib.tags())
      if (coll.empty() || std::string_view(t->coll) == coll) tagJson(lib, *t, arr.add<JsonObject>());
  });
  return q.json(200, d);
}

// PUT {coll, disk, nickname}: coll is a collection id (or name); disk defaults to 1; an empty
// nickname becomes "<collection> disk <n>" (or the collection's name for a one-disk one).
esp_err_t putTag(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;  // the body first: one left unread would garble the next request
  const string uid = rfid::normaliseUid(q.param(0));
  if (uid.empty()) return q.error(400, "invalid", "A tag's ID is 4, 7 or 10 bytes: 8, 14 or 20 hex digits.");
  const string coll = in["coll"] | "";
  if (coll.empty()) return q.error(400, "invalid", "Choose the collection the tag puts in the drive.");
  library::Tag t;
  bool found = false;
  string name;
  int of = 0;
  libstore::read([&](const library::Library &lib) {
    if (const library::Tag *old = lib.tag(uid)) t = library::Tag(*old);
    const library::Collection *c = lib.collection(coll);
    if (!c) c = lib.collectionByName(coll);
    if (c) {
      found = true;
      t.coll = S(c->id);
      name = S(c->name);
      of = (int)c->disks.size();
    }
  });
  if (!found) return q.error(400, "invalid", "There's no collection " + coll + ".");
  t.uid = uid;
  t.disk = in["disk"] | 1;
  if (!in["nickname"].isNull()) t.nickname = string(in["nickname"] | "");
  if (string(t.nickname.data(), t.nickname.size()).find_first_not_of(' ') == string::npos) {
    string n = of > 1 ? name + " disk " + std::to_string(t.disk) : name;
    size_t chars = 0, cut = n.size();
    for (size_t i = 0; i < n.size(); i++)
      if (((unsigned char)n[i] & 0xC0) != 0x80 && chars++ == library::MAX_NICKNAME) {
        cut = i;
        break;
      }
    t.nickname = n.substr(0, cut);
  }
  const Result r = libstore::putTag(t);
  if (!r.ok()) return fail(q, r);
  JsonDoc d;
  d["ok"] = true;
  libstore::read([&](const library::Library &lib) {
    if (const library::Tag *n = lib.tag(uid)) tagJson(lib, *n, d["tag"].to<JsonObject>());
  });
  d["message"] = "The tag now puts " + name + (of > 1 ? ", disk " + std::to_string(t.disk) + "," : "") + " in the drive.";
  return q.json(200, d);
}

esp_err_t deleteTag(web::Req &q) {
  const string uid = rfid::normaliseUid(q.param(0));
  if (uid.empty()) return q.error(400, "invalid", "A tag's ID is 4, 7 or 10 bytes: 8, 14 or 20 hex digits.");
  const Result r = libstore::purge(library::Kind::Tag, uid);
  if (!r.ok()) return fail(q, r);
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "The drive forgot the tag. It can be linked again at any time.";
  return q.json(200, d);
}

// {uid: "<hex>"} puts a simulated tag on the reader; {uid: null} takes it away.
esp_err_t postSim(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  const string uid = in["uid"].isNull() ? "" : string(in["uid"] | "");
  string err;
  if (!rfid::simulate(uid, &err)) return q.error(400, "invalid", err);
  JsonDoc d;
  d["ok"] = true;
  d["sim"] = !uid.empty();
  d["message"] = uid.empty() ? "The simulated tag is gone." : "A simulated tag is on the reader.";
  return q.json(200, d);
}

}  // namespace

void beginRfid() {
  web::on(HTTP_GET, "/api/rfid", getRfid);
  web::on(HTTP_POST, "/api/rfid/sim", postSim);
  web::on(HTTP_GET, "/api/tags", getTags);
  web::on(HTTP_PUT, "/api/tags/*", putTag, web::ASYNC);
  web::on(HTTP_DELETE, "/api/tags/*", deleteTag, web::ASYNC);
  state::provide("rfid", rfid::state);
  // Always listed: without a reader the page says how to wire one. The capability (a reader that
  // answers) only decides the screen bar's chip.
  webui::addPage({"rfid", "RFID Tags", "Link the tag in a printed floppy to a collection.", "tag", "pages/rfid.js", 40,
                  nullptr});
}

}  // namespace api
