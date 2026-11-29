// api_touch.cpp - the front panel's API: the touch logo (state, calibration, test mode,
// simulation) and the drive light's flash test; state providers touch and leds (fast while a page
// watches them). See docs/web-api.md.
#include <string>

#include "activity_led.h"
#include "api.h"
#include "touch_logo.h"
#include "web.h"
#include "web_ws.h"

namespace api {

namespace {

using std::string;

esp_err_t ok(web::Req &q, const string &message) {
  JsonDoc d;
  d["ok"] = true;
  d["message"] = message;
  return q.json(200, d);
}

esp_err_t getTouch(web::Req &q) {
  JsonDoc d;
  touchlogo::state(d.to<JsonObject>());
  return q.json(200, d);
}

esp_err_t postCalibrate(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  const string step = in["step"] | "";
  string err;
  if (!touchlogo::calibrate(step, &err)) return q.error(400, "invalid", err);
  return ok(q, step == "cancel" ? "Calibration stopped." : "Measuring for 3 seconds.");
}

// Saving a setting writes NVS, a few ms: fine in the server task, as PATCH /api/settings is.
esp_err_t postSave(web::Req &q) {
  string msg, err;
  if (!touchlogo::saveCalibration(&msg, &err)) return q.error(400, "invalid", err);
  return ok(q, msg);
}

esp_err_t postTest(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (!in["on"].is<bool>()) return q.error(400, "invalid", "Say whether test mode is on or off.");
  const bool on = in["on"];
  touchlogo::setTest(on);
  return ok(q, on ? "Test mode is on: touches don't change disks." : "Test mode is off.");
}

// {delta: <int> | null, noise?: <int>, ms?: <int>}: null ends the simulation; ms ends it by itself.
esp_err_t postSim(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (in["delta"].isNull()) {
    touchlogo::simOff();
    return ok(q, "The simulation is off.");
  }
  if (!in["delta"].is<int32_t>() || !(in["noise"].isNull() || in["noise"].is<uint32_t>()) ||
      !(in["ms"].isNull() || (in["ms"].is<uint32_t>() && in["ms"].as<uint32_t>() <= 60000)))
    return q.error(400, "invalid", "The reading, its noise and its length (up to 60000 ms) are whole numbers.");
  touchlogo::sim(in["delta"].as<int32_t>(), in["noise"] | 0, in["ms"] | 0u);
  return ok(q, "The touch reading is simulated.");
}

esp_err_t postLedTest(web::Req &q) {
  if (!activityled::test())
    return q.error(409, "off", "The drive light's brightness is 0, so there's nothing to see. Turn it up first.");
  return ok(q, "Flashing the drive light 3 times.");
}

}  // namespace

void beginFront() {
  web::on(HTTP_GET, "/api/touch", getTouch);
  web::on(HTTP_POST, "/api/touch/calibrate", postCalibrate);
  web::on(HTTP_POST, "/api/touch/calibrate/save", postSave);
  web::on(HTTP_POST, "/api/touch/test", postTest);
  web::on(HTTP_POST, "/api/touch/sim", postSim);
  web::on(HTTP_POST, "/api/leds/test", postLedTest);
  state::provide("touch", touchlogo::state, 1000, 100);
  state::provide("leds", activityled::state, 1000, 100);
}

}  // namespace api
