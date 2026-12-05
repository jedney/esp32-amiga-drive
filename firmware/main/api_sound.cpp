// api_sound.cpp - the drive sounds' API: their state and a way to play each one; the state
// provider sound. See docs/web-api.md.
#include <string>

#include "api.h"
#include "sound.h"
#include "web.h"
#include "web_ws.h"

namespace api {

namespace {

using std::string;

esp_err_t getSound(web::Req &q) {
  JsonDoc d;
  sound::state(d.to<JsonObject>());
  return q.json(200, d);
}

// {what: "spin"|"step"|"seek"|"insert"|"eject"|"swap", steps?: 1-80 (seek)}
esp_err_t postTest(web::Req &q) {
  JsonDoc in;
  if (!q.jsonBody(in)) return ESP_OK;
  const string what = in["what"] | "";
  if (!(in["steps"].isNull() || in["steps"].is<int>()))
    return q.error(400, "invalid", "The number of steps is a whole number from 1 to 80.");
  JsonDoc st;
  sound::state(st.to<JsonObject>());
  string err;
  if (!st["ok"]) return q.error(503, "unavailable", "The sound hardware isn't answering, so there's nothing to play.");
  if (!sound::test(what, in["steps"] | 40, &err)) return q.error(400, "invalid", err);
  JsonDoc d;
  d["ok"] = true;
  d["audible"] = st["audible"];
  d["message"] = st["audible"] ? "Playing it now." : "Nothing to hear: the sound is muted or its volume is 0.";
  return q.json(200, d);
}

}  // namespace

void beginSound() {
  web::on(HTTP_GET, "/api/sound", getSound);
  web::on(HTTP_POST, "/api/sound/test", postTest);
  state::provide("sound", sound::state);
}

}  // namespace api
