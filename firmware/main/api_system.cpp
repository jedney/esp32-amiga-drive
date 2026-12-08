// api_system.cpp - GET /api/info, /api/ui, /api/state; POST /api/time, /api/system/restart.
// State providers: drive, sys, rev. See docs/web-api.md.
#include <driver/temperature_sensor.h>
#include <esp_app_desc.h>
#include <esp_chip_info.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <math.h>
#include <time.h>

#include <atomic>

#include "api.h"
#include "app.h"
#include "gw_device.h"
#include "library_store.h"
#include "media.h"
#include "net.h"
#include "ota.h"
#include "settings_nvs.h"
#include "web.h"
#include "web_ws.h"
#include "webui.h"

namespace api {

namespace {

std::atomic<uint32_t> settingsRev{1};
temperature_sensor_handle_t tsens = nullptr;

std::string isoTime() {
  if (!net::timeValid()) return "";
  const time_t t = time(nullptr);
  struct tm tm;
  gmtime_r(&t, &tm);
  char b[32];
  strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return b;
}

float chipTemp() {
  float c = 0;
  if (!tsens || temperature_sensor_get_celsius(tsens, &c) != ESP_OK) return NAN;
  return c;
}

esp_err_t getInfo(web::Req &q) {
  const esp_app_desc_t *app = esp_app_get_description();
  JsonDoc d;
  d["name"] = "Retro Amiga Drive";
  d["fw"] = app->version;
  d["idf"] = esp_get_idf_version();
  esp_chip_info_t ci;
  esp_chip_info(&ci);
  char chip[48];
  snprintf(chip, sizeof chip, "ESP32-S3 rev %d.%d, %d cores", ci.revision / 100, ci.revision % 100, ci.cores);
  d["chip"] = chip;
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char m[18];
  snprintf(m, sizeof m, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  d["mac"] = m;
  d["serial"] = gwdev::usbSerial();
  d["uptimeS"] = (uint32_t)(esp_timer_get_time() / 1000000);
  const std::string t = isoTime();
  if (t.empty()) d["time"] = nullptr;
  else d["time"] = t;
  d["timeValid"] = !t.empty();
  d["buildDate"] = std::string(app->date) + " " + app->time;
  const esp_partition_t *run = esp_ota_get_running_partition();
  const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
  d["partitions"]["running"] = run ? run->label : "";
  d["partitions"]["next"] = next ? next->label : "";
  ota::status(d["ota"].to<JsonObject>());
  return q.json(200, d);
}

esp_err_t getUi(web::Req &q) {
  JsonDoc d;
  webui::manifest(d.to<JsonObject>());
  return q.json(200, d);
}

esp_err_t getState(web::Req &q) {
  JsonDoc d;
  state::snapshot(d.to<JsonObject>());
  return q.json(200, d);
}

esp_err_t postTime(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (!in["epochMs"].is<long long>() && !in["epochMs"].is<double>())
    return q.error(400, "invalid", "The time must be given as epochMs, milliseconds since 1970.");
  const int64_t ms = in["epochMs"].as<long long>();
  JsonDoc d;
  d["set"] = net::setTimeFromClient(ms);
  d["timeValid"] = net::timeValid();
  return q.json(200, d);
}

void restartNow(void *) { esp_restart(); }

// ASYNC: saving the disks may take seconds.
esp_err_t postRestart(web::Req &q) {
  // Changes waiting for an SD card that was taken out live only in RAM: a restart would lose them.
  if (!media::orphans().empty())
    return q.error(409, "unsaved",
                   "Changes to a disk are waiting for its SD card, and a restart would lose them. Put the card back, or "
                   "save or discard them on the Storage page first.");
  if (!media::flushNow(30000))
    return q.error(503, "unsaved",
                   "The drive couldn't finish saving disk changes, so it didn't restart. Try again in a moment.");
  libstore::savePending();
  JsonDoc d;
  d["ok"] = true;
  d["message"] = "The drive is restarting.";
  const esp_err_t e = q.json(200, d);
  CONSOLE.println("web: restart requested");
  esp_timer_create_args_t a = {};
  a.callback = restartNow;
  a.name = "restart";
  esp_timer_handle_t t;
  if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, 500 * 1000);
  return e;
}

void sysState(JsonObject o) {
  o["fw"] = esp_app_get_description()->version;
  o["uptimeS"] = (uint32_t)(esp_timer_get_time() / 1000000);
  o["heapFree"] = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  o["heapMin"] = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
  o["psramFree"] = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  o["psramMin"] = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
  const float t = chipTemp();
  if (t == t) o["tempC"] = (int)(t * 10 + (t < 0 ? -0.5f : 0.5f)) / 10.0;
  else o["tempC"] = nullptr;
  o["timeValid"] = net::timeValid();
}

void revState(JsonObject o) {
  o["settings"] = (uint32_t)settingsRev;
  o["ui"] = webui::rev();
}

}  // namespace

void beginSystem() {
  temperature_sensor_config_t tc = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
  if (temperature_sensor_install(&tc, &tsens) != ESP_OK || temperature_sensor_enable(tsens) != ESP_OK) tsens = nullptr;
  settings::Registry &r = settings::registry();
  r.onChange("*", [](const settings::Def &, const std::string &) { settingsRev++; });
  r.addGroup({"ui", "Admin page", "The drive's admin page itself.", "appearance", 90});
  settings::Def d;
  d.key = "ui.wizardDone";
  d.label = "Setup finished";
  d.tip = "Off: a phone or computer on the drive's setup network is offered the first-time setup again.";
  d.type = settings::Type::Bool;
  d.def = "off";
  d.advanced = true;
  r.add(d);
  d = settings::Def();
  d.key = "ui.level";
  d.label = "UI level";
  d.tip = "How much the admin page shows, in every browser: only the day-to-day pages, everything for setting the drive up, or every setting there is.";
  d.type = settings::Type::Enum;
  d.def = "clean";
  d.options = {{"clean", "Clean", "Day-to-day use: disks, collections, tags, labels and free space. Settings has only the look and the volume."},
               {"setup", "Setup", "Every page and the usual settings, for setting the drive up."},
               {"advanced", "Advanced", "Everything, including the settings most people never need to change."}};
  r.add(d);
  r.onChange("ui.level", [](const settings::Def &, const std::string &v) {
    webui::setLevel(v == "setup" ? "setup" : v == "advanced" ? "advanced" : "clean");
  }, true);

  web::on(HTTP_GET, "/api/info", getInfo);
  web::on(HTTP_GET, "/api/ui", getUi);
  web::on(HTTP_GET, "/api/state", getState);
  web::on(HTTP_POST, "/api/time", postTime);
  web::on(HTTP_POST, "/api/system/restart", postRestart, web::ASYNC);

  state::provide("sys", sysState, 2000);
  state::provide("rev", revState);

  webui::setCapability("wifi", true);
  webui::setCapability("console", true);
  webui::addPage({"about", "About", "Version, health and licences.", "info", "pages/about.js", 99, nullptr});
}

}  // namespace api
