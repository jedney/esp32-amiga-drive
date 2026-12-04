// web.h - the admin web server (esp_http_server, IPv4, port 80; docs/DESIGN.md "Web server").
//
// Guards, in order:
//   - connection: a peer that isn't on the IP allowlist (net.allow, lib/IpAllowlist) is closed
//     before any request is read.
//   - Host: must name the drive (its station address, 1.2.3.4, <wifi.host>, <wifi.host>.local).
//     Otherwise a request that came in on the setup network is redirected to http://1.2.3.4/
//     (captive portal), and one on the user's network gets 421 (DNS-rebinding guard).
//   - POST/PUT/PATCH/DELETE: header X-ARD: 1 (forces a CORS preflight, which the drive refuses),
//     and an Origin, if present, that names the drive. JSON bodies: Content-Type
//     application/json, at most 16 KB.
//   - WebSocket upgrade: the Host and Origin checks (WebSockets ignore CORS).
// web.devOrigin (advanced, for tools/webdev.py) adds one more accepted origin, with CORS headers.
//
// Routes: web::on(method, pattern, handler, flags). Patterns use lib/WebUtil's matchRoute ("*" =
// one path segment, "**" = the rest). Unknown /api/* paths get a JSON 404; other paths serve the
// packed web UI (tools/pack_web.py), or index.html for client-side routes.
//
// Threads: the server task (core 1, priority 5) runs the guards and the ordinary handlers. They
// must return quickly and never do file I/O: anything that may take long is flagged ASYNC and
// runs in one of three web workers (core 1, priority 4). With all busy, an ASYNC request gets 503.
#pragma once
#include <ArduinoJson.h>
#include "JsonAlloc.h"
#include <esp_http_server.h>
#include <stddef.h>
#include <stdint.h>

#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "WebUtil.h"

namespace web {

enum Flag : uint8_t {
  ASYNC = 1,     // runs in a web worker: may take seconds (uploads, scans, joins, slow commands)
  RAW_BODY = 2,  // the handler reads the body itself: any Content-Type, no size limit
  // A stretch of CPU work (tens of ms without blocking: a catalogue search, a file system's free
  // space): the handler runs at the main loop's priority, so the LEDs, button and touch logo still
  // get their passes. With or without ASYNC.
  MAIN_PRIO = 4,
};

constexpr size_t JSON_LIMIT = 16 * 1024;  // a JSON request body, unless the route reads RAW_BODY
constexpr uint32_t AP_IP = 0x01020304;    // 1.2.3.4
constexpr uint32_t LOOPBACK = 0x7F000001; // 127.0.0.1: the drive asking itself (no allowlist; Host 127.0.0.1)

// One request, as a handler sees it.
class Req {
public:
  Req(httpd_req_t *r, std::string path, std::vector<std::string> params);
  httpd_req_t *raw() const { return r_; }
  httpd_method_t method() const { return (httpd_method_t)r_->method; }
  const std::string &path() const { return path_; }   // without the query
  const std::string &param(size_t i) const;           // the route's "*" captures, in order
  const webutil::Query &query() const { return query_; }
  std::string header(const char *name) const;         // "" if absent
  uint32_t clientIp() const;                          // IPv4, host order
  size_t contentLength() const { return r_->content_len; }

  // Reads the whole body (at most `limit` bytes). On failure it has already sent the error
  // (413, or 400 when the client stops sending) and returns false.
  bool body(std::string *out, size_t limit = JSON_LIMIT);
  // Reads and parses a JSON body. On failure it has sent 400 {"error":"bad_json"} (or 413).
  bool jsonBody(JsonDocument &doc, size_t limit = JSON_LIMIT);
  // Reads and drops a body the handler left unread (the dispatcher's job, after the handler).
  void drain();

  // Responses: each sends the whole response once.
  esp_err_t json(int status, const JsonDocument &doc);
  esp_err_t json(int status, std::string text);  // already serialised
  // {"error":code,"message":message[,"detail":detail]}: message is plain language for the user.
  esp_err_t error(int status, const char *code, const std::string &message, const JsonDocument *detail = nullptr);
  esp_err_t send(int status, const char *type, const char *body, size_t len);
  // Adds a response header (before sending). The strings are copied.
  void setHeader(const char *name, const std::string &value);
  // A chunked response: begin(), any number of chunk(), then end().
  esp_err_t begin(int status, const char *type);
  esp_err_t chunk(const char *data, size_t n);
  esp_err_t end();
  bool responded() const { return responded_; }

private:
  void prepare(int status, const char *type);
  httpd_req_t *r_;
  std::string path_;
  std::vector<std::string> params_;
  webutil::Query query_;
  std::deque<std::string> keep_;  // header strings: httpd keeps pointers until the response is sent
  bool responded_ = false;
  bool bodyRead_ = false;
};

using Handler = std::function<esp_err_t(Req &)>;

// Registers a route (before or after begin()). The first matching route wins.
void on(httpd_method_t method, const char *pattern, Handler fn, uint8_t flags = 0);

// Runs fn in a web worker. False (fn not run) if both workers are busy.
bool runInWorker(std::function<void()> fn);

// Registers web.devOrigin, starts the server and the WebSocket hub. Call after net::begin()
// and after the modules that register routes.
void begin();

// For the WebSocket hub (web_ws.cpp).
httpd_handle_t server();
webutil::HostNames hostNames();
bool hostOk(httpd_req_t *r);                // the Host header names the drive
bool originOk(const std::string &origin);   // an Origin that may drive the drive (or the dev origin)
uint32_t peerIp(int fd);                    // 0 if unknown
uint32_t localIp(int fd);                   // the drive's address the connection came in on

// The canonical status line ("404 Not Found").
const char *statusText(int status);

}  // namespace web
