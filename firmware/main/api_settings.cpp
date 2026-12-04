// api_settings.cpp - GET /api/settings (schema and values, secrets masked) and PATCH
// /api/settings (all-or-nothing). See docs/web-api.md.
#include "api.h"
#include "settings_nvs.h"
#include "web.h"
#include "webui.h"

namespace api {

namespace {

esp_err_t getSettings(web::Req &q) { return q.json(200, settings::registry().toJson(false)); }

esp_err_t patchSettings(web::Req &q) {
  std::string body;
  if (!q.body(&body)) return ESP_OK;
  settings::Registry &r = settings::registry();
  const bool restartBefore = r.restartNeeded();
  const settings::Report rep = r.fromJson(body, true);
  if (!rep.ok()) {
    if (rep.invalid.empty())  // not a JSON object
      return q.error(400, "bad_json", "The drive couldn't read those settings (they must be a JSON object).");
    JsonDoc detail;
    for (const auto &kv : rep.invalid) detail[kv.first] = kv.second;
    const std::string first = rep.invalid[0].second;
    return q.error(400, "invalid",
                   rep.invalid.size() == 1 ? "Nothing was changed: " + first
                                           : "Nothing was changed: " + first + " (and " +
                                                 std::to_string(rep.invalid.size() - 1) + " more)",
                   &detail);
  }
  JsonDoc d;
  JsonArray changed = d["changed"].to<JsonArray>();
  bool restart = false;
  for (const std::string &k : rep.applied) {
    changed.add(k);
    if (const settings::Def *def = r.def(k)) restart |= def->restart;
  }
  d["restart"] = restart || (r.restartNeeded() && !restartBefore);
  d["restartNeeded"] = r.restartNeeded();
  return q.json(200, d);
}

}  // namespace

void beginSettings() {
  // ~27 KB of JSON, written directly (Registry::toJson, 0.145): an ArduinoJson document of it took
  // ~45 ms of CPU, which stopped the main loop in the server task (0.142), and at the main loop's
  // priority shared the CPU with it in many 5-10 ms gaps instead (0.144).
  web::on(HTTP_GET, "/api/settings", getSettings);
  // Saving a setting writes NVS, which takes a few ms: fine in the server task.
  web::on(HTTP_PATCH, "/api/settings", patchSettings);

  webui::addPage({"settings", "Settings", "Wi-Fi, sound, drive behaviour and network access.", "prefs",
                  "pages/settings.js", 80, nullptr});
}

}  // namespace api
