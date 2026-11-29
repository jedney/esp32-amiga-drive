// api_labels.cpp - the labels API (docs/web-api.md, "Labels"): each collection's label picture,
// its thumbnail and a generated candidate; the prompt; making a label with OpenAI; the Labels
// page. Pictures are read and written in web workers (ASYNC); the status is memory only.
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "AmigaDb.h"
#include "api.h"
#include "app.h"
#include "label_gen.h"
#include "label_store.h"
#include "media.h"
#include "sdcard.h"
#include "settings_nvs.h"
#include "web.h"
#include "webui.h"

namespace api {

namespace {

using library::Err;
using library::Result;
using std::string;

esp_err_t fail(web::Req &q, const Result &r) {
  switch (r.err) {
    case Err::NotFound: return q.error(404, "not_found", r.message);
    case Err::Conflict: return q.error(409, "conflict", r.message);
    case Err::Storage: return q.error(500, "storage", r.message);
    case Err::Locked: return q.error(503, "locked", r.message);
    default: return q.error(400, "invalid", r.message);
  }
}

// Reads and drops what's left of a body, so the browser gets the answer (it may still be sending).
bool drainBody(web::Req &q, size_t left) {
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
esp_err_t refuse(web::Req &q, size_t unread, int status, const char *code, const string &msg) {
  const bool drained = unread <= labels::MAX_BYTES && drainBody(q, unread);
  q.error(status, code, msg);
  return drained ? ESP_OK : ESP_FAIL;
}

// ------------------------------------------------------------------ GET /api/labels/{id}
esp_err_t getLabel(web::Req &q) {
  const string id = q.param(0);
  const labels::Info i = labels::info(id);
  if (!i.found) return q.error(404, "not_found", "There's no collection " + id + ".");
  const bool thumb = q.query().has("thumb"), cand = q.query().has("candidate");
  string path, etag;
  if (cand) {
    path = i.candidate;
    if (path.empty()) return q.error(404, "no_candidate", "There's no new label waiting for " + i.name + ".");
  } else {
    if (i.label.empty()) return q.error(404, "no_label", i.name + " has no label yet.");
    path = thumb ? i.thumb : i.label;
    etag = i.etag + (thumb ? "-t" : "");
    if (webutil::etagMatches(q.header("If-None-Match"), etag)) {
      q.setHeader("ETag", webutil::quoteEtag(etag));
      return q.send(304, "text/plain", "", 0);
    }
  }
  std::unique_ptr<sdcard::Busy> busy;
  if (storepath::volumeOf(path) == storepath::Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return q.error(409, "no_card", string(sdcard::notIn()) + " The label is on it.");
  }
  FILE *f = fopen(media::fullPath(path).c_str(), "rb");
  if (!f) {
    if (thumb) return q.error(404, "no_thumb", "The label has no thumbnail yet.");
    return q.error(404, "missing", "The label's picture isn't there.");
  }
  constexpr size_t CHUNK = 16 * 1024;
  char *buf = (char *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) {
    fclose(f);
    return q.error(503, "busy", "The drive is short of memory. Try again in a moment.");
  }
  if (cand) {
    q.setHeader("Cache-Control", "no-store");
  } else {
    q.setHeader("Cache-Control", "no-cache");
    q.setHeader("ETag", webutil::quoteEtag(etag));
  }
  esp_err_t e = q.begin(200, labels::mimeOf(path));
  for (size_t n; e == ESP_OK && (n = fread(buf, 1, CHUNK, f)) > 0;) e = q.chunk(buf, n);
  fclose(f);
  heap_caps_free(buf);
  return e == ESP_OK ? q.end() : e;
}

// ------------------------------------------------------------------ PUT /api/labels/{id}
esp_err_t putLabel(web::Req &q) {
  const string id = q.param(0);
  const bool thumb = q.query().has("thumb");
  const size_t n = q.contentLength();
  string type = q.header("Content-Type");
  const size_t semi = type.find(';');
  if (semi != string::npos) type.resize(semi);
  const bool known = type == "image/jpeg" || type == "image/png" || type == "image/webp";
  if (!known || (thumb && type != "image/jpeg"))
    return refuse(q, n, 415, "bad_type", thumb ? "A thumbnail is a JPEG picture (image/jpeg)." : "A label is a JPEG, PNG or WebP picture.");
  if (n == 0) return q.error(400, "invalid", "The picture is empty.");
  if (n > (thumb ? labels::MAX_THUMB : labels::MAX_BYTES))
    return refuse(q, n, 413, "too_large", thumb ? "A thumbnail can be at most 512 KB." : "A label picture can be at most 6 MB.");
  // The first bytes say what it really is.
  uint8_t head[16];
  size_t got = 0;
  int stalls = 0;
  while (got < sizeof head && got < n) {
    const int k = httpd_req_recv(q.raw(), (char *)head + got, std::min(sizeof head, n) - got);
    if (k == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 3) continue;
    if (k <= 0) return q.error(400, "incomplete", "The picture stopped arriving. Try again.");
    got += (size_t)k;
  }
  const string ext = labels::sniff(head, got);
  if (ext.empty() || (thumb && ext != ".jpg"))
    return refuse(q, n - got, 415, "bad_type", "That file isn't a JPEG, PNG or WebP picture.");
  size_t left = n - got;
  const labels::Reader read = [&](uint8_t *buf, size_t len) -> int {
    int stall = 0;
    for (;;) {
      const int k = httpd_req_recv(q.raw(), (char *)buf, len);
      if (k == HTTPD_SOCK_ERR_TIMEOUT && ++stall < 3) continue;
      if (k > 0) left -= (size_t)k;
      return k > 0 ? k : -1;
    }
  };
  const Result r = labels::save(id, thumb, ext, head, got, n, read);
  if (!r.ok()) {
    if (left && left <= labels::MAX_BYTES) drainBody(q, left);
    return fail(q, r);
  }
  const labels::Info i = labels::info(id);
  JsonDoc d;
  d["ok"] = true;
  d["path"] = r.id;
  d["etag"] = i.etag;
  d["message"] = thumb ? "The thumbnail is saved." : i.name + "'s label is saved.";
  return q.json(200, d);
}

esp_err_t deleteLabel(web::Req &q) {
  const Result r = labels::remove(q.param(0));
  if (!r.ok()) return fail(q, r);
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "The label is deleted.";
  return q.json(200, d);
}

// ------------------------------------------------------------------ prompt, generation
void fieldsJson(JsonObject o, const labelprompt::Fields &f) {
  o["title"] = f.title;
  o["name"] = f.name;
  o["publisher"] = f.publisher;
  if (f.year) o["year"] = f.year;
  else o["year"] = nullptr;
  o["of"] = f.of;
  o["style"] = f.style;
}

esp_err_t getPrompt(web::Req &q) {
  const labelgen::Prompt p = labelgen::prompt(q.param(0));
  if (!p.found) return q.error(404, "not_found", "There's no collection " + q.param(0) + ".");
  JsonDoc d;
  d["id"] = q.param(0);
  d["name"] = p.name;
  d["prompt"] = p.prompt;
  d["contentSection"] = p.contentLinked;
  d["generateSection"] = p.contentAttached;
  d["before"] = p.before;
  d["after"] = p.after;
  fieldsJson(d["fields"].to<JsonObject>(), p.fields);
  if (!p.catalogueId.empty()) d["catalogueId"] = p.catalogueId;
  else d["catalogueId"] = nullptr;
  d["refsOn"] = settings::registry().getBool("labels.refs");
  d["candidate"] = !labels::info(q.param(0)).candidate.empty();
  JsonArray refs = d["references"].to<JsonArray>();
  for (const auto &r : p.refs) {
    JsonObject x = refs.add<JsonObject>();
    x["kind"] = amigadb::imageKindName((uint8_t)r.kind);
    x["region"] = r.region;
    x["url"] = r.url;
  }
  return q.json(200, d);
}

esp_err_t postGenerate(web::Req &q) {
  JsonDoc in;
  if (q.contentLength() > 0 && !q.jsonBody(in)) return ESP_OK;
  if (!in["content"].isNull() && !in["content"].is<const char *>()) return q.error(400, "invalid", "content is the label's details as text.");
  std::vector<string> skip;
  if (!in["skipRefs"].isNull()) {
    if (!in["skipRefs"].is<JsonArrayConst>()) return q.error(400, "invalid", "skipRefs is a list of reference picture addresses.");
    for (JsonVariantConst v : in["skipRefs"].as<JsonArrayConst>()) skip.push_back(v | "");
  }
  string err, code;
  const uint32_t job = labelgen::start(q.param(0), in["content"] | "", skip, &err, &code);
  if (!job) {
    const int status = code == "not_found" ? 404 : code == "busy" ? 409 : code == "invalid" ? 400 : 409;
    return q.error(status, code.c_str(), err);
  }
  JsonDoc d;
  d["ok"] = true;
  d["jobId"] = job;
  d["message"] = "Making the label. It takes up to 2 minutes.";
  return q.json(202, d);
}

esp_err_t postAccept(web::Req &q) {
  const Result r = labels::accept(q.param(0));
  if (!r.ok()) return fail(q, r);
  const labels::Info i = labels::info(q.param(0));
  JsonDoc d;
  d["ok"] = true;
  d["etag"] = i.etag;
  d["message"] = i.name + " has its new label.";
  return q.json(200, d);
}

esp_err_t postDiscard(web::Req &q) {
  const Result r = labels::discard(q.param(0));
  if (!r.ok()) return fail(q, r);
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "The new label is thrown away.";
  return q.json(200, d);
}

esp_err_t postCancel(web::Req &q) {
  if (!labelgen::cancel()) return q.error(409, "idle", "No label is being made.");
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "Stopping.";
  return q.json(200, d);
}

esp_err_t getStatus(web::Req &q) {
  const labelgen::Status s = labelgen::status();
  JsonDoc d;
  d["keySet"] = s.keySet;
  d["model"] = s.model;
  d["quality"] = s.quality;
  d["internetOk"] = s.internetOk;
  d["why"] = s.why;
  d["busy"] = s.busy;
  d["refsOn"] = settings::registry().getBool("labels.refs");
  if (s.job) {
    JsonObject j = d["job"].to<JsonObject>();
    j["id"] = s.job;
    j["coll"] = s.collId;
    j["state"] = s.state;
    j["stage"] = s.stage;
    j["msg"] = s.message;
    j["elapsed"] = s.elapsedS;
  } else {
    d["job"] = nullptr;
  }
  JsonArray u = d["unmatched"].to<JsonArray>();
  for (const string &x : labels::unmatched()) u.add(x);
  return q.json(200, d);
}

}  // namespace

void beginLabels() {
  labelgen::begin();
  web::on(HTTP_GET, "/api/labels/status", getStatus);
  web::on(HTTP_POST, "/api/labels/cancel", postCancel);
  web::on(HTTP_GET, "/api/labels/*/prompt", getPrompt, web::ASYNC);
  web::on(HTTP_POST, "/api/labels/*/generate", postGenerate, web::ASYNC);
  web::on(HTTP_POST, "/api/labels/*/accept", postAccept, web::ASYNC);
  web::on(HTTP_POST, "/api/labels/*/discard", postDiscard, web::ASYNC);
  web::on(HTTP_GET, "/api/labels/*", getLabel, web::ASYNC);
  web::on(HTTP_PUT, "/api/labels/*", putLabel, web::ASYNC | web::RAW_BODY);
  web::on(HTTP_DELETE, "/api/labels/*", deleteLabel, web::ASYNC);
  webui::addPage({"labels", "Labels", "Make, preview and print the labels for your printed floppies: one per collection.",
                  "label", "pages/labels.js", 50, nullptr});
}

}  // namespace api
