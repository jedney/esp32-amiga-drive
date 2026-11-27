// api_net.cpp - GET /api/net, GET /api/wifi/scan, POST /api/wifi/join, POST /api/wifi/forget.
// State provider: net. See docs/web-api.md.
#include <memory>

#include "IpAllowlist.h"
#include "api.h"
#include "app.h"
#include "net.h"
#include "settings_nvs.h"
#include "web.h"
#include "web_ws.h"

namespace api {

namespace {

constexpr uint32_t JOIN_WAIT_MS = 30000;

std::string ipOrEmpty(uint32_t ip) { return ip ? ipallow::ipStr(ip) : ""; }

void netState(JsonObject o) {
  const net::Status s = net::status();
  o["state"] = net::stateName(s.state);
  o["ssid"] = s.ssid;
  o["ip"] = ipOrEmpty(s.ip);
  o["mask"] = ipOrEmpty(s.mask);
  o["gw"] = ipOrEmpty(s.gw);
  o["dns"] = ipOrEmpty(s.dns);
  o["rssi"] = s.rssi;
  o["channel"] = s.channel;
  o["host"] = s.host;
  o["lastError"] = s.lastError;
  o["timeValid"] = s.timeValid;
  JsonObject ap = o["ap"].to<JsonObject>();
  ap["up"] = s.apUp;
  ap["forced"] = s.apForced;
  ap["clients"] = s.apClients;
  ap["ssid"] = s.apSsid;
  ap["ip"] = "1.2.3.4";
}

esp_err_t getNet(web::Req &q) {
  JsonDocument d;
  netState(d.to<JsonObject>());
  JsonArray allow = d["allow"].to<JsonArray>();
  for (const std::string &s : settings::registry().getList("net.allow")) allow.add(s);
  JsonArray always = d["always"].to<JsonArray>();
  always.add(ipallow::apSubnet().str());
  d["callerIp"] = ipallow::ipStr(q.clientIp());
  return q.json(200, d);
}

// ASYNC: a scan takes 2-4 s.
esp_err_t getScan(web::Req &q) {
  std::vector<net::ScanResult> list;
  std::string err;
  if (!net::scan(list, &err)) return q.error(503, "scan_failed", err);
  JsonDocument d;
  JsonArray arr = d["networks"].to<JsonArray>();
  for (const net::ScanResult &r : list) {
    JsonObject o = arr.add<JsonObject>();
    o["ssid"] = r.ssid;
    o["rssi"] = r.rssi;
    o["secure"] = r.secure;
    o["channel"] = r.channel;
  }
  return q.json(200, d);
}

struct JoinWait {
  SemaphoreHandle_t done = xSemaphoreCreateBinary();
  bool ok = false;
  uint32_t ip = 0;
  std::string error;
  ~JoinWait() { vSemaphoreDelete(done); }
};

// ASYNC: waits up to 30 s for the outcome (also sent as a toast and a net state change).
esp_err_t postJoin(web::Req &q) {
  JsonDocument in;
  if (!q.jsonBody(in)) return ESP_OK;
  const std::string ssid = in["ssid"] | "";
  const std::string pass = in["pass"] | "";
  if (ssid.empty() || ssid.size() > 32)
    return q.error(400, "invalid", "The network name must be 1 to 32 characters.");
  if (pass.size() > 63) return q.error(400, "invalid", "The Wi-Fi password can be at most 63 characters.");
  if (!pass.empty() && pass.size() < 8)
    return q.error(400, "invalid", "A Wi-Fi password has at least 8 characters (or none for an open network).");
  auto w = std::make_shared<JoinWait>();
  net::join(ssid, pass, [w, ssid](bool ok, uint32_t ip, const std::string &error) {
    w->ok = ok;
    w->ip = ip;
    w->error = error;
    xSemaphoreGive(w->done);
    if (ok) webws::toast("info", "Joined \"" + ssid + "\" as " + ipallow::ipStr(ip));
    else webws::toast("error", "Couldn't join \"" + ssid + "\": " + error);
  });
  JsonDocument d;
  if (xSemaphoreTake(w->done, pdMS_TO_TICKS(JOIN_WAIT_MS)) != pdTRUE) {
    d["ok"] = false;
    d["pending"] = true;
    d["error"] = "Still trying to join. The result will appear on the page.";
    return q.json(200, d);
  }
  d["ok"] = w->ok;
  if (w->ok) {
    d["ip"] = ipallow::ipStr(w->ip);
    d["host"] = net::status().host + ".local";
  } else {
    d["error"] = w->error;
  }
  return q.json(200, d);
}

esp_err_t postForget(web::Req &q) {
  net::forget();
  JsonDocument d;
  d["ok"] = true;
  d["message"] = "The drive forgot the Wi-Fi network and started its setup network.";
  return q.json(200, d);
}

}  // namespace

void beginNet() {
  web::on(HTTP_GET, "/api/net", getNet);
  web::on(HTTP_GET, "/api/wifi/scan", getScan, web::ASYNC);
  web::on(HTTP_POST, "/api/wifi/join", postJoin, web::ASYNC);
  web::on(HTTP_POST, "/api/wifi/forget", postForget);
  state::provide("net", netState);
}

}  // namespace api
