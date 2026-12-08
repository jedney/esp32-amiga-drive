// web_ws.cpp - see web_ws.h.
//
// Threads: the hub task builds state and log frames; web workers build command replies; the
// server task receives frames and alone sends them. Outgoing frames wait in a queue per client
// (under `mtx`), and one queued server job (flushWork) sends whatever is waiting, so the
// server's small work queue never fills however many frames are pending.
#include "web_ws.h"

#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <lwip/sockets.h>
#include <string.h>

#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

#include "WebUtil.h"
#include "app.h"
#include "console.h"
#include "logtee.h"
#include "web.h"

namespace state {

namespace {
struct Entry {
  std::string name;
  Provider fn;
  uint32_t periodMs;
  uint32_t lastRun = 0;
  bool ran = false;
  uint32_t watchedMs = 0, lastFast = 0;
};
std::mutex provMtx;
std::vector<Entry> providers;
}  // namespace

void provide(const char *name, Provider fn, uint32_t periodMs, uint32_t watchedMs) {
  if (watchedMs && watchedMs < 50) watchedMs = 50;
  std::lock_guard<std::mutex> l(provMtx);
  for (Entry &e : providers)
    if (e.name == name) {
      e.fn = std::move(fn);
      e.periodMs = periodMs < 250 ? 250 : periodMs;
      e.watchedMs = watchedMs;
      return;
    }
  providers.push_back({name, std::move(fn), periodMs < 250 ? 250 : periodMs, 0, false, watchedMs, 0});
}

void snapshot(JsonObject out) {
  std::vector<std::pair<std::string, Provider>> list;
  {
    std::lock_guard<std::mutex> l(provMtx);
    for (const Entry &e : providers) list.emplace_back(e.name, e.fn);
  }
  for (auto &p : list) p.second(out[p.first].to<JsonObject>());
}

}  // namespace state

namespace webws {

namespace {

constexpr uint32_t TICK_MS = 50;
constexpr uint32_t LOG_MS = 100, STATE_MS = 250;
constexpr uint32_t PING_MS = 20000, SILENT_MS = 60000;
constexpr size_t LOG_FRAME_TEXT = 6000;   // line text per log frame (with JSON: under 8 KB)
constexpr size_t BACKLOG_MAX = 64 * 1024;  // a client further behind skips log lines
constexpr size_t MAX_IN = 2048;            // largest frame a client may send
constexpr size_t CMD_OUTPUT_MAX = 16 * 1024;
constexpr int SEND_TIMEOUT_S = 2;          // a client that takes nothing for this long is dropped

enum Topic : uint8_t { STATE = 1, LOG = 2, JOB = 4, TOAST = 8, RFID = 16 };
const struct {
  const char *name;
  uint8_t bit;
} TOPICS[] = {{"state", STATE}, {"log", LOG}, {"job", JOB}, {"toast", TOAST}, {"rfid", RFID}};

uint8_t topicBit(const char *name) {
  for (const auto &t : TOPICS)
    if (!strcmp(t.name, name)) return t.bit;
  return 0;
}

struct Msg {
  httpd_ws_type_t type;
  std::string text;
};

struct Client {
  int fd = -1;
  uint8_t topics = 0;
  uint32_t lastRx = 0, lastPing = 0;
  bool logGap = false;     // log lines were skipped: tell it before the next ones
  bool wantState = false;  // send every provider's state next tick
  uint32_t watch = 0;      // providers watched (bit = index in state::providers)
  bool closing = false;
  std::deque<Msg> out;
  size_t pending = 0;  // bytes waiting in `out`
};

httpd_handle_t hd = nullptr;
std::mutex mtx;
Client cl[MAX_CLIENTS];
std::atomic<bool> flushQueued{false};
std::atomic<uint32_t> freshWatch{0};  // providers someone has just begun to watch: send them once
uint32_t logCursor = 0;  // hub task only

Client *findLocked(int fd) {
  for (Client &c : cl)
    if (c.fd == fd && fd >= 0) return &c;
  return nullptr;
}

void enqueueLocked(Client &c, httpd_ws_type_t type, std::string text) {
  if (c.closing) return;
  c.pending += text.size();
  c.out.push_back({type, std::move(text)});
}

void flushWork(void *);

void scheduleFlush() {
  if (flushQueued.exchange(true)) return;
  if (httpd_queue_work(hd, flushWork, nullptr) != ESP_OK) flushQueued = false;  // the hub retries
}

// In the server task: sends every waiting frame.
void flushWork(void *) {
  flushQueued = false;
  for (int i = 0; i < MAX_CLIENTS; i++) {
    for (;;) {
      Msg m;
      int fd;
      {
        std::lock_guard<std::mutex> l(mtx);
        Client &c = cl[i];
        if (c.fd < 0 || c.closing || c.out.empty()) break;
        m = std::move(c.out.front());
        c.out.pop_front();
        c.pending -= m.text.size();
        fd = c.fd;
      }
      httpd_ws_frame_t f = {};
      f.type = m.type;
      f.payload = (uint8_t *)m.text.data();
      f.len = m.text.size();
      if (httpd_ws_get_fd_info(hd, fd) != HTTPD_WS_CLIENT_WEBSOCKET ||
          httpd_ws_send_frame_async(hd, fd, &f) != ESP_OK) {
        {
          std::lock_guard<std::mutex> l(mtx);
          if (Client *c = findLocked(fd)) {
            c->closing = true;
            c->out.clear();
            c->pending = 0;
          }
        }
        httpd_sess_trigger_close(hd, fd);
        break;
      }
    }
  }
}

void sendTo(int fd, std::string text) {
  webutil::sanitizeUtf8(&text);
  {
    std::lock_guard<std::mutex> l(mtx);
    Client *c = findLocked(fd);
    if (!c) return;
    enqueueLocked(*c, HTTPD_WS_TYPE_TEXT, std::move(text));
  }
  scheduleFlush();
}

void sendToTopic(uint8_t bit, std::string text) {
  webutil::sanitizeUtf8(&text);
  bool any = false;
  {
    std::lock_guard<std::mutex> l(mtx);
    for (Client &c : cl)
      if (c.fd >= 0 && (c.topics & bit)) {
        enqueueLocked(c, HTTPD_WS_TYPE_TEXT, text);
        any = true;
      }
  }
  if (any) scheduleFlush();
}

// ------------------------------------------------------------------ incoming
void runCommand(int fd, long id, const std::string &line) {
  const std::string shown = "> " + console::redacted(line);
  logtee::append(logring::Src::Web, 'I', shown.data(), shown.size());
  console::CappedOut out(CMD_OUTPUT_MAX);
  const bool known = console::run(line, out);
  if (out.truncated) out.text += "\n(output cut short: it was longer than 16 KB)\n";
  JsonDoc d;
  d["t"] = "cmdout";
  d["id"] = id;
  d["ok"] = known;
  d["text"] = out.text;
  std::string s;
  serializeJson(d, s);
  sendTo(fd, std::move(s));
}

void handleText(int fd, const std::string &text) {
  JsonDoc d;
  if (deserializeJson(d, text) || !d.is<JsonObject>()) return;
  const char *t = d["t"] | "";
  if (!strcmp(t, "sub")) {
    uint8_t mask = 0;
    for (JsonVariantConst v : d["topics"].as<JsonArrayConst>())
      if (v.is<const char *>()) mask |= topicBit(v.as<const char *>());
    std::lock_guard<std::mutex> l(mtx);
    if (Client *c = findLocked(fd)) {
      if ((mask & STATE) && !(c->topics & STATE)) c->wantState = true;
      c->topics = mask;
    }
  } else if (!strcmp(t, "watch")) {
    uint32_t mask = 0;
    {
      std::lock_guard<std::mutex> l(state::provMtx);
      for (JsonVariantConst v : d["names"].as<JsonArrayConst>())
        for (size_t i = 0; i < state::providers.size() && i < 32; i++)
          if (state::providers[i].watchedMs && state::providers[i].name == (v | "")) mask |= 1u << i;
    }
    std::lock_guard<std::mutex> l(mtx);
    if (Client *c = findLocked(fd)) {
      freshWatch |= mask & ~c->watch;
      c->watch = mask;
    }
  } else if (!strcmp(t, "cmd")) {
    const long id = d["id"] | 0L;
    const std::string line = d["line"] | "";
    if (!web::runInWorker([fd, id, line]() { runCommand(fd, id, line); })) {
      JsonDoc r;
      r["t"] = "cmdout";
      r["id"] = id;
      r["ok"] = false;
      r["busy"] = true;
      r["text"] = "The drive is busy with another transfer. Try again in a moment.";
      std::string s;
      serializeJson(r, s);
      sendTo(fd, std::move(s));
    }
  } else if (!strcmp(t, "ping")) {
    sendTo(fd, "{\"t\":\"pong\"}");
  }
}

esp_err_t wsHandler(httpd_req_t *r) {
  const int fd = httpd_req_to_sockfd(r);
  httpd_ws_frame_t f = {};
  if (httpd_ws_recv_frame(r, &f, 0) != ESP_OK) return ESP_FAIL;
  if (f.len > MAX_IN) return ESP_FAIL;  // nothing the page sends is this big: close
  std::string buf(f.len, '\0');
  if (f.len) {
    f.payload = (uint8_t *)&buf[0];
    if (httpd_ws_recv_frame(r, &f, f.len) != ESP_OK) return ESP_FAIL;
  }
  {
    std::lock_guard<std::mutex> l(mtx);
    if (Client *c = findLocked(fd)) c->lastRx = millis();
  }
  if (f.type == HTTPD_WS_TYPE_TEXT) handleText(fd, buf);
  return ESP_OK;
}

esp_err_t refuseHandshake(httpd_req_t *r, int status, const char *code, const char *message) {
  JsonDoc d;
  d["error"] = code;
  d["message"] = message;
  std::string s;
  serializeJson(d, s);
  httpd_resp_set_status(r, web::statusText(status));
  httpd_resp_set_type(r, "application/json");
  httpd_resp_send(r, s.data(), (ssize_t)s.size());
  return ESP_FAIL;  // the connection closes
}

esp_err_t preHandshake(httpd_req_t *r) {
  if (!web::hostOk(r)) return refuseHandshake(r, 421, "wrong_host", "This address doesn't belong to the drive.");
  char origin[128] = "";
  if (httpd_req_get_hdr_value_len(r, "Origin") >= sizeof origin) {
    return refuseHandshake(r, 403, "forbidden", "This connection came from another web site, so the drive refused it.");
  }
  httpd_req_get_hdr_value_str(r, "Origin", origin, sizeof origin);
  if (*origin && !web::originOk(origin))
    return refuseHandshake(r, 403, "forbidden", "This connection came from another web site, so the drive refused it.");
  return ESP_OK;
}

esp_err_t sendNow(httpd_req_t *r, httpd_ws_type_t type, const std::string &text) {
  httpd_ws_frame_t f = {};
  f.type = type;
  f.payload = (uint8_t *)text.data();
  f.len = text.size();
  return httpd_ws_send_frame(r, &f);
}

esp_err_t postHandshake(httpd_req_t *r) {
  const int fd = httpd_req_to_sockfd(r);
  bool added = false;
  {
    std::lock_guard<std::mutex> l(mtx);
    for (Client &c : cl)
      if (c.fd < 0) {
        c = Client();
        c.fd = fd;
        c.lastRx = c.lastPing = millis();
        added = true;
        break;
      }
  }
  if (!added) {
    // Close code 1013 (try again later), big-endian, then the reason.
    std::string body = "\x03\xF5" "Too many connections: try again later";
    sendNow(r, HTTPD_WS_TYPE_CLOSE, body);
    return ESP_FAIL;
  }
  const timeval tv = {SEND_TIMEOUT_S, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  JsonDoc d;
  d["t"] = "hello";
  d["fw"] = esp_app_get_description()->version;
  JsonDoc all;
  state::snapshot(all.to<JsonObject>());
  if (all["rev"].is<JsonObject>()) d["rev"] = all["rev"];
  else d["rev"].to<JsonObject>();
  std::string s;
  serializeJson(d, s);
  sendNow(r, HTTPD_WS_TYPE_TEXT, s);
  return ESP_OK;
}

// ------------------------------------------------------------------ hub
uint8_t subscribed() {
  uint8_t m = 0;
  std::lock_guard<std::mutex> l(mtx);
  for (const Client &c : cl)
    if (c.fd >= 0) m |= c.topics;
  return m;
}

void pumpLog() {
  if (!(subscribed() & LOG)) {
    logCursor = logtee::lastSeq();  // a new subscriber gets lines from now on (history: GET /api/log)
    return;
  }
  for (int batch = 0; batch < 4; batch++) {
    std::string lines;
    const logring::ReadResult rr = logtee::read(logCursor, LOG_FRAME_TEXT, [&](const logring::Line &x) {
      char head[96];
      snprintf(head, sizeof head, "%s{\"seq\":%lu,\"ms\":%lu,\"src\":\"%s\",\"lvl\":\"%c\",\"text\":\"",
               lines.empty() ? "" : ",", (unsigned long)x.seq, (unsigned long)x.ms, logring::srcName(x.src),
               x.level);
      lines += head;
      webutil::jsonEscape(&lines, x.text, x.len);
      lines += "\"}";
    });
    if (!rr.lines) return;
    logCursor = rr.lastSeq;
    const std::string frame =
        std::string("{\"t\":\"log\"") + (rr.gap ? ",\"gap\":true" : "") + ",\"lines\":[" + lines + "]}";
    bool any = false;
    {
      std::lock_guard<std::mutex> l(mtx);
      for (Client &c : cl) {
        if (c.fd < 0 || !(c.topics & LOG)) continue;
        if (c.pending > BACKLOG_MAX) {  // too far behind: skip it ahead
          c.logGap = true;
          continue;
        }
        if (c.logGap) {
          enqueueLocked(c, HTTPD_WS_TYPE_TEXT, "{\"t\":\"log\",\"gap\":true,\"lines\":[]}");
          c.logGap = false;
        }
        enqueueLocked(c, HTTPD_WS_TYPE_TEXT, frame);
        any = true;
      }
    }
    if (any) scheduleFlush();
  }
}

void pumpState() {
  static std::map<std::string, std::string> last;  // hub task only
  // With nobody subscribed to state, build nothing: the providers take locks (the media lock the
  // USB task uses among them) and their JSON costs CPU every 250 ms. A client that subscribes asks
  // for the full state, and then every provider runs first, so it never gets old data.
  bool anyone = false, fresh = false;
  {
    std::lock_guard<std::mutex> l(mtx);
    for (const Client &c : cl)
      if (c.fd >= 0 && (c.topics & STATE)) {
        anyone = true;
        fresh |= c.wantState;
      }
  }
  if (!anyone) return;
  const uint32_t now = millis();
  std::vector<std::pair<std::string, state::Provider>> due;
  {
    std::lock_guard<std::mutex> l(state::provMtx);
    for (state::Entry &e : state::providers)
      if (fresh || !e.ran || now - e.lastRun >= e.periodMs) {
        e.ran = true;
        e.lastRun = now;
        due.emplace_back(e.name, e.fn);
      }
  }
  std::string diff;
  for (auto &p : due) {
    JsonDoc d;
    p.second(d.to<JsonObject>());
    std::string s;
    serializeJson(d, s);
    std::string &old = last[p.first];
    if (s == old) continue;
    old = s;
    diff += (diff.empty() ? "" : ",") + std::string("\"") + p.first + "\":" + s;
  }
  std::string full;
  bool any = false;
  std::lock_guard<std::mutex> l(mtx);
  for (Client &c : cl) {
    if (c.fd < 0 || !(c.topics & STATE)) continue;
    if (c.wantState && !fresh) continue;  // subscribed since the check above: next tick, with every provider run
    if (c.wantState) {
      if (full.empty()) {
        for (const auto &kv : last) full += (full.empty() ? "" : ",") + std::string("\"") + kv.first + "\":" + kv.second;
      }
      enqueueLocked(c, HTTPD_WS_TYPE_TEXT, "{\"t\":\"state\",\"full\":true,\"d\":{" + full + "}}");
      c.wantState = false;
      any = true;
    } else if (!diff.empty()) {
      enqueueLocked(c, HTTPD_WS_TYPE_TEXT, "{\"t\":\"state\",\"d\":{" + diff + "}}");
      any = true;
    }
  }
  if (any) scheduleFlush();
}

// The watched providers, at their fast rate, to the clients that watch them.
void pumpWatched() {
  static std::map<std::string, std::string> last;  // hub task only
  uint32_t watched = 0;
  {
    std::lock_guard<std::mutex> l(mtx);
    for (const Client &c : cl)
      if (c.fd >= 0 && (c.topics & STATE)) watched |= c.watch;
  }
  if (!watched) return;
  const uint32_t now = millis();
  const uint32_t fresh = freshWatch.exchange(0);
  struct Due {
    uint32_t bit;
    std::string name;
    state::Provider fn;
  };
  std::vector<Due> due;
  {
    std::lock_guard<std::mutex> l(state::provMtx);
    for (size_t i = 0; i < state::providers.size() && i < 32; i++) {
      state::Entry &e = state::providers[i];
      const uint32_t bit = 1u << i;
      if (!(watched & bit) || !e.watchedMs) continue;
      // Half a tick early beats a whole tick late.
      if (!(fresh & bit) && now - e.lastFast + TICK_MS / 2 < e.watchedMs) continue;
      e.lastFast = now;
      due.push_back({bit, e.name, e.fn});
    }
  }
  bool any = false;
  for (const Due &p : due) {
    JsonDoc d;
    p.fn(d.to<JsonObject>());
    std::string s;
    serializeJson(d, s);
    std::string &old = last[p.name];
    if (s == old && !(fresh & p.bit)) continue;
    old = s;
    const std::string frame = "{\"t\":\"state\",\"d\":{\"" + p.name + "\":" + s + "}}";
    std::lock_guard<std::mutex> l(mtx);
    for (Client &c : cl) {
      if (c.fd < 0 || !(c.topics & STATE) || !(c.watch & p.bit) || c.pending > BACKLOG_MAX) continue;
      enqueueLocked(c, HTTPD_WS_TYPE_TEXT, frame);
      any = true;
    }
  }
  if (any) scheduleFlush();
}

void keepalive() {
  const uint32_t now = millis();
  std::vector<int> drop;
  {
    std::lock_guard<std::mutex> l(mtx);
    for (Client &c : cl) {
      if (c.fd < 0 || c.closing) continue;
      if (now - c.lastRx > SILENT_MS) {
        c.closing = true;
        drop.push_back(c.fd);
      } else if (now - c.lastPing >= PING_MS) {
        c.lastPing = now;
        enqueueLocked(c, HTTPD_WS_TYPE_PING, "");
      }
    }
  }
  for (int fd : drop) httpd_sess_trigger_close(hd, fd);
}

void hubTask(void *) {
  uint32_t lastLog = 0, lastState = 0, lastKeep = 0;
  for (;;) {
    delay(TICK_MS);
    const uint32_t now = millis();
    if (now - lastLog >= LOG_MS) {
      lastLog = now;
      pumpLog();
    }
    if (now - lastState >= STATE_MS) {
      lastState = now;
      pumpState();
    }
    pumpWatched();
    if (now - lastKeep >= 1000) {
      lastKeep = now;
      keepalive();
    }
    bool pending = false;
    {
      std::lock_guard<std::mutex> l(mtx);
      for (const Client &c : cl) pending |= c.fd >= 0 && !c.out.empty();
    }
    if (pending) scheduleFlush();  // also retries a flush the server couldn't queue
  }
}

}  // namespace

void begin(httpd_handle_t server) {
  hd = server;
  httpd_uri_t u = {};
  u.uri = "/ws";
  u.method = HTTP_GET;
  u.handler = wsHandler;
  u.is_websocket = true;
  u.ws_pre_handshake_cb = preHandshake;
  u.ws_post_handshake_cb = postHandshake;
  httpd_register_uri_handler(hd, &u);
  logCursor = logtee::lastSeq();
  // Its stack is in PSRAM (internal RAM is short; it never maps flash itself: CLAUDE.md "PSRAM stacks and flash").
  if (xTaskCreatePinnedToCoreWithCaps(hubTask, "web_hub", 6144, nullptr, 2, nullptr, 1,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
    CONSOLE.println("  ! web: no memory for the WebSocket task; the web page won't update live");
}

void toast(const char *level, const std::string &text) {
  JsonDoc d;
  d["t"] = "toast";
  d["level"] = level;
  d["text"] = text;
  std::string s;
  serializeJson(d, s);
  sendToTopic(TOAST, std::move(s));
}

void broadcast(const char *topic, const std::string &json) {
  if (const uint8_t bit = topicBit(topic)) sendToTopic(bit, json);
}

void closed(int fd) {
  std::lock_guard<std::mutex> l(mtx);
  if (Client *c = findLocked(fd)) *c = Client();
}

int clients() {
  int n = 0;
  std::lock_guard<std::mutex> l(mtx);
  for (const Client &c : cl) n += c.fd >= 0;
  return n;
}

}  // namespace webws
