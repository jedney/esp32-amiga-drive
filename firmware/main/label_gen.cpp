// label_gen.cpp - see label_gen.h.
//
// The request (checked against the OpenAI docs, 29 Nov 2026): with reference images,
// POST <labels.endpoint>/edits with a JSON body whose "images" are [{"image_url": "<LaunchBox
// URL>"}] (OpenAI fetches them itself; the drive never downloads them); without,
// POST <labels.endpoint>/generations. Both take model, prompt, size 1504x1696, quality,
// output_format jpeg, output_compression 92, background opaque, n 1, and answer with the picture
// as base64 in data[0].b64_json.
//
// The answer is read with a 1 s socket timeout so the job can show the time taken and stop when
// cancelled (esp_http_client keeps its state across a timed-out fetch_headers()/read()).
#include "label_gen.h"

#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <string.h>

#include <ArduinoJson.h>
#include <algorithm>
#include <atomic>
#include <mutex>

#include "AmigaDb.h"
#include "JsonAlloc.h"
#include "WebUtil.h"
#include "app.h"
#include "catalogue.h"
#include "console.h"
#include "label_store.h"
#include "library_store.h"
#include "net.h"
#include "settings_nvs.h"
#include "web.h"
#include "web_ws.h"

extern const char brief_start[] asm("_binary_label_prompt_default_txt_start");

namespace labelgen {

namespace {

using std::string;

const char *const DEFAULT_ENDPOINT = "https://api.openai.com/v1/images";
const char *const DEFAULT_MODEL = "gpt-image-2.5-flare";
constexpr const char *SIZE = "1504x1696";      // D17: multiples of 16, ratio 0.887 (the label's 0.882)
constexpr int COMPRESSION = 92;
constexpr uint32_t WAIT_LIMIT_MS = 180000;     // OpenAI: "complex prompts may take up to 2 minutes"
constexpr size_t ERR_BODY = 2048;

string S(const library::Str &s) { return string(s.data(), s.size()); }
settings::Registry &reg() { return settings::registry(); }
// A long Text setting in a buffer above 4 KB (PSRAM on the drive: settings::BIG_TEXT).
string bigText(const char *key) {
  string s;
  s.reserve(settings::BIG_TEXT);
  reg().get(key, &s);
  return s;
}

// ------------------------------------------------------------------ the job's state
std::mutex sm;
Status st;                       // keySet/model/... are filled in by status()
std::atomic<bool> busy{false}, stop{false};
std::atomic<uint32_t> nextJob{1};

struct Job {
  uint32_t id;
  string coll, name, title, content;
  std::vector<string> refs;
  uint32_t started;
};

void publish(const Job &j, const char *state, const string &stage, const string &msg, const string &candidate = "",
             const string &notice = "") {
  const uint32_t el = (millis() - j.started) / 1000;
  {
    std::lock_guard<std::mutex> g(sm);
    st.job = j.id;
    st.collId = j.coll;
    st.state = state;
    st.stage = stage;
    st.message = msg;
    st.elapsedS = el;
  }
  JsonDoc d;
  d["t"] = "job";
  d["id"] = j.id;
  d["kind"] = "label";
  d["state"] = state;
  d["coll"] = j.coll;
  d["name"] = j.name;
  d["stage"] = stage;
  d["msg"] = msg;
  d["elapsed"] = el;
  if (!candidate.empty()) d["candidate"] = candidate;
  if (!notice.empty()) d["notice"] = notice;
  string s;
  serializeJson(d, s);
  webws::broadcast("job", s);
}

bool internet(string *why) {
  const net::Status n = net::status();
  if (n.state == net::State::Connected && n.ip) return true;
  *why = "The drive needs internet access for this: join it to your Wi-Fi first.";
  return false;
}

// ------------------------------------------------------------------ one HTTP exchange
struct Reply {
  int status = 0;            // HTTP status, 0 if none came
  string netErr;             // the request failed before an answer (plain language)
  bool cancelled = false, timedOut = false;
  string errBody;            // the first 2 KB of a non-2xx answer
  uint8_t *img = nullptr;    // the decoded picture (PSRAM)
  size_t len = 0, cap = 0;
  bool badImage = false;     // no image, bad base64, or too big
  ~Reply() { heap_caps_free(img); }
};

struct Decode {
  Reply *r;
  webutil::Base64Decoder *dec;
};
void onBytes(void *ctx, const uint8_t *d, size_t n) {
  Reply *r = (Reply *)ctx;
  if (r->len + n > r->cap) {
    size_t want = r->cap ? r->cap * 2 : 1536 * 1024;
    while (want < r->len + n) want *= 2;
    if (want > labels::MAX_BYTES) want = labels::MAX_BYTES;
    if (r->len + n > want) {
      r->badImage = true;
      return;
    }
    uint8_t *p = (uint8_t *)heap_caps_realloc(r->img, want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
      r->badImage = true;
      return;
    }
    r->img = p;
    r->cap = want;
  }
  memcpy(r->img + r->len, d, n);
  r->len += n;
}
void onChars(void *ctx, const char *s, size_t n) {
  Decode *x = (Decode *)ctx;
  if (!x->dec->feed(s, n)) x->r->badImage = true;
}

void call(const Job &j, const string &url, const string &body, Reply &rep) {
  const string key = reg().get("labels.key");
  const bool https = url.compare(0, 8, "https://") == 0;
  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.method = HTTP_METHOD_POST;
  cfg.timeout_ms = 20000;  // the connection and TLS handshake
  cfg.buffer_size = 4100;     // above 4 KB: PSRAM (internal RAM is short)
  cfg.buffer_size_tx = 4100;
  cfg.disable_auto_redirect = true;
  cfg.keep_alive_enable = false;
  if (https) cfg.crt_bundle_attach = esp_crt_bundle_attach;
  esp_http_client_handle_t c = esp_http_client_init(&cfg);
  if (!c) {
    rep.netErr = "The drive is short of memory. Try again in a moment.";
    return;
  }
  const string auth = "Bearer " + key;
  esp_http_client_set_header(c, "Content-Type", "application/json");
  esp_http_client_set_header(c, "Authorization", auth.c_str());
  publish(j, "running", "contacting", "Contacting OpenAI…");
  esp_err_t e = esp_http_client_open(c, (int)body.size());
  size_t off = 0;
  while (e == ESP_OK && off < body.size()) {
    const int k = esp_http_client_write(c, body.data() + off, (int)std::min<size_t>(body.size() - off, 4096));
    if (k <= 0) e = ESP_FAIL;
    else off += (size_t)k;
  }
  if (e != ESP_OK) {
    rep.netErr = "The drive couldn't reach OpenAI. Check that your Wi-Fi network has internet access.";
    esp_http_client_cleanup(c);
    return;
  }
  esp_http_client_set_timeout_ms(c, 1000);
  const uint32_t t0 = millis();
  uint32_t lastTick = 0;
  int64_t cl;
  for (;;) {
    cl = esp_http_client_fetch_headers(c);
    if (cl != -ESP_ERR_HTTP_EAGAIN) break;
    if (stop) {
      rep.cancelled = true;
      break;
    }
    if (millis() - t0 > WAIT_LIMIT_MS) {
      rep.timedOut = true;
      break;
    }
    const uint32_t s = (millis() - j.started) / 1000;
    if (s != lastTick) {
      lastTick = s;
      publish(j, "running", "drawing", "Drawing your label… " + std::to_string(s) + " s");
    }
  }
  if (rep.cancelled || rep.timedOut) {
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return;
  }
  if (cl < 0) {
    rep.netErr = "OpenAI closed the connection without an answer. Try again.";
    esp_http_client_cleanup(c);
    return;
  }
  rep.status = esp_http_client_get_status_code(c);
  const bool ok = rep.status >= 200 && rep.status < 300;
  if (ok) publish(j, "running", "downloading", "Downloading…");
  webutil::Base64Decoder dec(onBytes, &rep);
  Decode dx{&rep, &dec};
  webutil::JsonStringStream scan("b64_json", onChars, &dx);
  char *buf = (char *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  bool readFail = !buf;
  uint32_t lastData = millis();
  while (buf) {
    const int k = esp_http_client_read(c, buf, 4096);
    if (k == -ESP_ERR_HTTP_EAGAIN) {
      if (stop) {
        rep.cancelled = true;
        break;
      }
      if (millis() - lastData > 30000) {
        readFail = true;
        break;
      }
      continue;
    }
    if (k < 0) {
      readFail = true;
      break;
    }
    if (k == 0) {
      if (!esp_http_client_is_complete_data_received(c) && !(ok && scan.complete())) readFail = true;
      break;
    }
    lastData = millis();
    if (ok) {
      scan.feed(buf, (size_t)k);
      if (rep.badImage) break;
    } else if (rep.errBody.size() < ERR_BODY) {
      rep.errBody.append(buf, std::min<size_t>((size_t)k, ERR_BODY - rep.errBody.size()));
    }
  }
  heap_caps_free(buf);
  esp_http_client_close(c);
  esp_http_client_cleanup(c);
  if (rep.cancelled) return;
  if (ok) {
    if (!scan.complete() || !dec.finish() || rep.badImage || rep.len < 4) {
      rep.badImage = true;
      if (readFail) rep.netErr = "The picture stopped arriving from OpenAI before it was complete. Try again.";
    }
  } else if (readFail && rep.errBody.empty()) {
    rep.netErr = "OpenAI's answer stopped arriving. Try again.";
  }
}

// What went wrong, in plain language. *refFetch: OpenAI couldn't fetch a reference image.
string explain(const Reply &r, bool *refFetch) {
  *refFetch = false;
  JsonDoc d;
  string msg, code, type;
  if (!deserializeJson(d, r.errBody)) {
    msg = d["error"]["message"] | "";
    code = d["error"]["code"] | "";
    type = d["error"]["type"] | "";
  }
  string low = msg + " " + code + " " + type;
  for (char &ch : low) ch = (char)tolower((unsigned char)ch);
  auto has = [&](const char *w) { return low.find(w) != string::npos; };
  if (r.status == 401) return "OpenAI didn't accept the API key. Check it in Settings → Labels.";
  if (r.status == 403 && has("verif"))
    return "Your OpenAI organisation must be verified before it can make images. See platform.openai.com → Settings → Organization.";
  if (r.status == 429)
    return "OpenAI says you've reached a limit (too many requests, or no credit left). Try later or check your OpenAI billing.";
  if (r.status == 400 && (has("moderation") || has("safety") || has("content_policy")))
    return "OpenAI refused this picture. Try changing the style notes.";
  if (r.status == 400 && has("image") &&
      (has("download") || has("fetch") || has("retriev") || has("url") || has("access") || has("could not") || has("unable"))) {
    *refFetch = true;
    return "OpenAI couldn't fetch the original artwork.";
  }
  if (r.status == 404 && has("model")) return "OpenAI doesn't know the model '" + reg().get("labels.model") + "'. Check it in Settings → Labels.";
  if (r.status >= 500) return "OpenAI had a problem making the picture. Try again in a few minutes.";
  if (!msg.empty()) return "OpenAI couldn't make the picture: " + msg;
  return "OpenAI couldn't make the picture (it answered " + std::to_string(r.status) + ").";
}

string requestBody(const Job &j, const string &content, const std::vector<string> &refs) {
  const string brief = bigText("labels.brief");
  JsonDoc d;
  d["model"] = reg().get("labels.model");
  d["prompt"] = labelprompt::build(brief, content);
  d["size"] = SIZE;
  d["quality"] = reg().get("labels.quality");
  d["output_format"] = "jpeg";
  d["output_compression"] = COMPRESSION;
  d["background"] = "opaque";
  d["n"] = 1;
  if (!refs.empty()) {
    JsonArray a = d["images"].to<JsonArray>();
    for (const string &u : refs) a.add<JsonObject>()["image_url"] = u;
  }
  string s;
  serializeJson(d, s);
  return s;
}

void finish(const Job &j, const char *state, const string &msg, const string &candidate = "", const string &notice = "") {
  publish(j, state, state, msg, candidate, notice);
  CONSOLE.printf("labels: %s (%s): %s after %lu s\n", j.coll.c_str(), j.name.c_str(), msg.c_str(),
                 (unsigned long)((millis() - j.started) / 1000));
}

void run(Job *j) {
  string endpoint = reg().get("labels.endpoint");
  while (!endpoint.empty() && endpoint.back() == '/') endpoint.pop_back();
  std::vector<string> refs = j->refs;
  string content = j->content, notice;
  for (int attempt = 0; attempt < 2; attempt++) {
    if (refs.empty()) content = labelprompt::withoutReferences(content, j->title);
    const string url = endpoint + (refs.empty() ? "/generations" : "/edits");
    const string body = requestBody(*j, content, refs);
    CONSOLE.printf("labels: %s: asking OpenAI (%s, request %u bytes, %u reference image%s)\n", j->coll.c_str(),
                   reg().get("labels.model").c_str(), (unsigned)(body.size()),
                   (unsigned)refs.size(), refs.size() == 1 ? "" : "s");
    Reply rep;
    call(*j, url, body, rep);
    if (rep.cancelled) {
      finish(*j, "cancelled", "Stopped. Nothing was changed.");
      break;
    }
    if (rep.timedOut) {
      finish(*j, "failed", "OpenAI took too long to answer (over 3 minutes). Try again.");
      break;
    }
    if (!rep.netErr.empty()) {
      finish(*j, "failed", rep.netErr);
      break;
    }
    if (rep.status < 200 || rep.status >= 300) {
      bool refFetch;
      const string why = explain(rep, &refFetch);
      CONSOLE.printf("labels: %s: OpenAI answered %d\n", j->coll.c_str(), rep.status);
      if (refFetch && !refs.empty() && attempt == 0) {
        refs.clear();  // once more, from the description only
        notice = "OpenAI couldn't fetch the original artwork, so this label was made from the description only.";
        continue;
      }
      finish(*j, "failed", why);
      break;
    }
    if (rep.badImage || rep.len < 2 || rep.img[0] != 0xFF || rep.img[1] != 0xD8) {
      finish(*j, "failed", rep.netErr.empty() ? "OpenAI's answer didn't hold a JPEG picture. Try again." : rep.netErr);
      break;
    }
    publish(*j, "running", "saving", "Saving…");
    // A web worker writes the file: this task's stack is in PSRAM, and a flash write that has to
    // turn the cache off may not run on such a stack (IDF asserts).
    string path;
    library::Result r = library::Result::fail(library::Err::Storage, "The drive is busy. Make the label again in a moment.");
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    bool queued = false;
    for (int i = 0; done && i < 300 && !(queued = web::runInWorker([&] {
                                           r = labels::saveCandidate(j->coll, rep.img, rep.len, &path);
                                           xSemaphoreGive(done);
                                         }));
         i++)
      vTaskDelay(pdMS_TO_TICKS(100));
    if (queued) xSemaphoreTake(done, portMAX_DELAY);
    if (done) vSemaphoreDelete(done);
    if (!r.ok()) {
      finish(*j, "failed", r.message);
      break;
    }
    CONSOLE.printf("labels: %s: picture of %u bytes kept as %s\n", j->coll.c_str(), (unsigned)rep.len, path.c_str());
    finish(*j, "done", "Your new label is ready.", "/api/labels/" + j->coll + "?candidate=1&v=" + std::to_string(j->id),
           notice);
    break;
  }
}

// The label job's task: made once, on the first job, and kept (its 12 KB stack is in PSRAM:
// internal RAM is short, and a TLS client needs a deep stack). Jobs come one at a time.
QueueHandle_t jobs;
void task(void *) {
  for (;;) {
    Job *j = nullptr;
    if (xQueueReceive(jobs, &j, portMAX_DELAY) != pdTRUE || !j) continue;
    run(j);
    delete j;
    busy = false;
  }
}
bool startTask() {
  if (jobs) return true;
  jobs = xQueueCreate(1, sizeof(Job *));
  if (!jobs) return false;
  if (xTaskCreatePinnedToCoreWithCaps(task, "labelgen", 12288, nullptr, 2, nullptr, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    vQueueDelete(jobs);
    jobs = nullptr;
    return false;
  }
  return true;
}

// ------------------------------------------------------------------ settings and console
bool checkEndpoint(string &v, string *err) {
  while (!v.empty() && v.back() == '/') v.pop_back();
  if (v.compare(0, 8, "https://") != 0 && v.compare(0, 7, "http://") != 0) {
    *err = "The address starts with https:// (or http:// for a test server).";
    return false;
  }
  for (char c : v)
    if ((unsigned char)c <= ' ' || c == '"') {
      *err = "The address can't hold spaces or quotes.";
      return false;
    }
  return true;
}

void registerSettings() {
  settings::Registry &r = reg();
  r.addGroup({"labels", "Labels", "Making label pictures for your printed floppies with OpenAI.", "label", 37});
  settings::Def d;
  d.group = "labels";
  d.key = "labels.key";
  d.label = "OpenAI API key";
  d.tip = "Your OpenAI API key, for making label pictures. Stored on the drive; it can't be read back. Each picture is charged to your OpenAI account.";
  d.type = settings::Type::Secret;
  d.maxLen = 300;
  d.pattern = "A-Za-z0-9_-";
  d.order = 1;
  r.add(d);
  d = settings::Def();
  d.group = "labels";
  d.key = "labels.model";
  d.label = "Image model";
  d.tip = "The OpenAI image model that draws the labels.";
  d.type = settings::Type::String;
  d.def = DEFAULT_MODEL;
  d.maxLen = 64;
  d.minLen = 1;
  d.pattern = "A-Za-z0-9._-";
  d.order = 2;
  r.add(d);
  d = settings::Def();
  d.group = "labels";
  d.key = "labels.quality";
  d.label = "Quality";
  d.tip = "Higher quality takes longer and costs more.";
  d.type = settings::Type::Enum;
  d.def = "high";
  d.options = {{"low", "Low", "Quick and cheap: fine for trying ideas."},
               {"medium", "Medium", "A balance of time, cost and detail."},
               {"high", "High", "The most detail, for printing. Slower and dearer."},
               {"auto", "Automatic", "OpenAI chooses."}};
  d.order = 3;
  r.add(d);
  d = settings::Def();
  d.group = "labels";
  d.key = "labels.refs";
  d.label = "Send the original artwork";
  d.tip = "Send the original artwork of the collection's catalogue title to OpenAI as example pictures, so the label looks like the real thing. OpenAI fetches them from the LaunchBox image server.";
  d.type = settings::Type::Bool;
  d.def = "on";
  d.order = 4;
  r.add(d);
  d = settings::Def();
  d.group = "labels";
  d.key = "labels.style";
  d.label = "Style notes";
  d.tip = "How the labels should look, in your own words. Goes at the end of every label's description.";
  d.type = settings::Type::String;
  d.def = labelprompt::DEFAULT_STYLE;
  d.maxLen = 300;
  d.order = 5;
  r.add(d);
  d = settings::Def();
  d.group = "labels";
  d.key = "labels.endpoint";
  d.label = "OpenAI address";
  d.tip = "Where the drive sends label requests. Change it only to test against a pretend server on your own computer.";
  d.type = settings::Type::String;
  d.def = DEFAULT_ENDPOINT;
  d.maxLen = 200;
  d.check = checkEndpoint;
  d.advanced = true;
  d.order = 6;
  r.add(d);
  d = settings::Def();
  d.group = "labels";
  d.key = "labels.brief";
  d.label = "Label brief";
  d.tip = "The instructions for every label picture: size, folds, safe areas. The line starting \"[Describe the label here\" is replaced by each collection's details.";
  d.type = settings::Type::Text;
  d.def = brief_start;
  d.maxLen = 8000;
  d.advanced = true;
  d.order = 7;
  r.add(d);
  d = settings::Def();
  d.group = "labels";
  d.key = "labels.content";
  d.label = "Label details template";
  d.tip = "What each collection's label says, with {title}, {disks_part}, {publisher_part}, {year_part}, {front_extra}, {spine}, {back}, {references_part} and {style} filled in.";
  d.type = settings::Type::Text;
  d.def = labelprompt::DEFAULT_CONTENT;
  d.maxLen = 4000;
  d.advanced = true;
  d.order = 8;
  r.add(d);
  r.onChange("labels.endpoint", [](const settings::Def &, const string &v) {
    if (v != DEFAULT_ENDPOINT) CONSOLE.printf("  ! labels: requests go to %s, not OpenAI\n", v.c_str());
  }, true);
}

bool cmdLabels(const console::Args &a, console::Out &out) {
  if (a.size() == 1) {
    const Status s = status();
    out.printf("labels: key %s, model %s, quality %s, internet %s\n", s.keySet ? "set" : "not set", s.model.c_str(),
               s.quality.c_str(), s.internetOk ? "yes" : s.why.c_str());
    if (s.job) out.printf("  job %lu for %s: %s (%s, %lu s)\n", (unsigned long)s.job, s.collId.c_str(), s.state.c_str(),
                          s.message.c_str(), (unsigned long)s.elapsedS);
    for (const string &u : labels::unmatched()) out.printf("  pictures in %s belong to no collection\n", u.c_str());
    return true;
  }
  if (a[1] == "cancel" && a.size() == 2) {
    out.println(cancel() ? "  stopping" : "  ! no label is being made");
    return true;
  }
  if (a[1] == "prompt" && a.size() == 3) {
    const Prompt p = prompt(a[2]);
    if (!p.found) {
      out.printf("  ! there's no collection %s\n", a[2].c_str());
      return true;
    }
    out.printf("  %s: title \"%s\", %d disk(s), publisher \"%s\", year %d, catalogue %s\n", p.name.c_str(),
               p.fields.title.c_str(), p.fields.of, p.fields.publisher.c_str(), p.fields.year,
               p.catalogueId.empty() ? "-" : p.catalogueId.c_str());
    out.printf("  prompt %u bytes; %u reference image(s)\n", (unsigned)p.prompt.size(), (unsigned)p.refs.size());
    for (const auto &r : p.refs) out.printf("    %s %s %s\n", amigadb::imageKindName((uint8_t)r.kind), r.region.c_str(), r.url.c_str());
    return true;
  }
  if (a[1] == "make" && a.size() == 3) {
    string err, code;
    const uint32_t id = start(a[2], "", {}, &err, &code);
    if (id) out.printf("  job %lu: making a label for %s (progress in the log)\n", (unsigned long)id, a[2].c_str());
    else out.printf("  ! %s\n", err.c_str());
    return true;
  }
  return false;
}

}  // namespace

// ------------------------------------------------------------------ public

Prompt prompt(const string &collId) {
  Prompt p;
  labelprompt::Source s;
  libstore::read([&](const library::Library &lib) {
    const library::Collection *c = lib.collection(collId);
    if (!c || !c->trashed.empty()) return;
    p.found = true;
    p.name = S(c->name);
    s.name = S(c->name);
    s.title = S(c->title);
    string common;
    bool agree = true;
    for (const library::Str &id : c->disks) {
      const library::Disk *d = lib.disk(id);
      if (!d) continue;
      s.disks.push_back({S(d->publisher), d->year});
      if (d->catalogue.empty() || (!common.empty() && S(d->catalogue) != common)) agree = false;
      else common = S(d->catalogue);
    }
    p.catalogueId = !c->catalogueId.empty() ? S(c->catalogueId) : agree ? common : "";
  });
  if (!p.found) return p;
  std::vector<labelprompt::RefImage> all;
  catalogue::Full f;
  if (!p.catalogueId.empty() && catalogue::present() && catalogue::entry(p.catalogueId, &f)) {
    s.catalogue = true;
    s.catName = f.title.name;
    s.catPublisher = f.title.publisher;
    s.catYear = f.title.year;
    for (const amigadb::Image &im : f.images)
      all.push_back({im.kind, amigadb::regionCode(im.region), string(amigadb::IMAGE_BASE_URL) + im.file});
  } else {
    p.catalogueId.clear();
  }
  p.fields = labelprompt::resolve(s);
  p.fields.style = reg().get("labels.style");
  p.refs = labelprompt::pickReferences(all);
  string tmpl = bigText("labels.content");
  if (tmpl.empty()) tmpl = labelprompt::DEFAULT_CONTENT;
  labelprompt::Fields linked = p.fields;  // copy-the-prompt always lists the artwork
  for (const auto &r : p.refs) linked.refUrls.push_back(r.url);
  if (reg().getBool("labels.refs")) p.fields.refUrls = linked.refUrls;
  // Internal RAM is short: each long string goes into a buffer above 4 KB (PSRAM), one at a time.
  auto big = [](string &&s) {
    string b;
    b.reserve(std::max(s.size() + 1, settings::BIG_TEXT));
    b.assign(s);
    return b;
  };
  p.contentLinked = big(labelprompt::content(tmpl, linked, labelprompt::Refs::Linked));
  p.contentAttached = big(labelprompt::content(tmpl, p.fields, labelprompt::Refs::Attached));
  tmpl.clear();
  const string brief = bigText("labels.brief");
  labelprompt::Split sp = labelprompt::splitBrief(brief, settings::BIG_TEXT);
  p.before = std::move(sp.before);
  p.after = std::move(sp.after);
  p.prompt = labelprompt::build(brief, p.contentLinked);
  return p;
}

uint32_t start(const string &collId, const string &content, const std::vector<string> &skip, string *err, string *code) {
  if (!reg().isSet("labels.key")) {
    *code = "no_key";
    *err = "Add your OpenAI API key in Settings → Labels first.";
    return 0;
  }
  if (!internet(err)) {
    *code = "no_internet";
    return 0;
  }
  const Prompt p = prompt(collId);
  if (!p.found) {
    *code = "not_found";
    *err = "There's no collection " + collId + ".";
    return 0;
  }
  if (content.size() > 8000) {
    *code = "invalid";
    *err = "The label's details can be at most 8000 characters.";
    return 0;
  }
  if (busy.exchange(true)) {
    *code = "busy";
    *err = "A label is being made already. Wait for it to finish, or stop it.";
    return 0;
  }
  Job *j = new Job;
  const uint32_t id = nextJob++;
  j->id = id;
  j->coll = collId;
  j->name = p.name;
  j->title = p.fields.title;
  j->content = content.empty() ? p.contentAttached : content;
  for (const string &u : p.fields.refUrls)
    if (std::find(skip.begin(), skip.end(), u) == skip.end()) j->refs.push_back(u);
  j->started = millis();
  stop = false;
  publish(*j, "running", "contacting", "Contacting OpenAI…");
  if (!startTask() || xQueueSend(jobs, &j, 0) != pdTRUE) {
    delete j;
    busy = false;
    *code = "busy";
    *err = "The drive is short of memory. Try again in a moment.";
    return 0;
  }
  return id;
}

bool cancel() {
  if (!busy) return false;
  stop = true;
  return true;
}

Status status() {
  Status s;
  {
    std::lock_guard<std::mutex> g(sm);
    s = st;
  }
  s.keySet = reg().isSet("labels.key");
  s.model = reg().get("labels.model");
  s.quality = reg().get("labels.quality");
  s.internetOk = internet(&s.why);
  s.busy = busy;
  return s;
}

void begin() {
  esp_log_level_set("HTTP_CLIENT", ESP_LOG_ERROR);  // every 1 s wait would log a warning
  registerSettings();
  console::add({"labels", "[make <coll> | cancel | prompt <coll>]",
                "the OpenAI label settings and job; make a label for a collection; the prompt's details",
                "Label pictures for your printed floppies, made with OpenAI.", "labels", 0, cmdLabels});
}

}  // namespace labelgen
