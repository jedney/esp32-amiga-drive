// api_console.cpp - GET /api/console/commands, POST /api/console, GET /api/log.
// See docs/web-api.md.
#include "api.h"
#include "app.h"
#include "console.h"
#include "logtee.h"
#include "web.h"
#include "webui.h"

namespace api {

namespace {

constexpr size_t OUTPUT_MAX = 16 * 1024;
constexpr long long LOG_DEFAULT = 16 * 1024, LOG_MAX = 32 * 1024;

esp_err_t getCommands(web::Req &q) {
  JsonDocument d;
  JsonArray arr = d["commands"].to<JsonArray>();
  for (const console::Command &c : console::all()) {
    JsonObject o = arr.add<JsonObject>();
    o["name"] = c.name;
    o["usage"] = c.usage;
    o["help"] = c.help;
    o["tip"] = c.tip;
    o["group"] = c.group;
    JsonObject f = o["flags"].to<JsonObject>();
    f["web"] = (c.flags & console::WEB) != 0;
    f["danger"] = (c.flags & console::DANGER) != 0;
    f["slow"] = (c.flags & console::SLOW) != 0;
  }
  return q.json(200, d);
}

// ASYNC: a command may take seconds (wifi scan, sync).
esp_err_t postConsole(web::Req &q) {
  JsonDocument in;
  if (!q.jsonBody(in)) return ESP_OK;
  if (!in["line"].is<const char *>()) return q.error(400, "invalid", "Send the command as {\"line\": \"...\"}.");
  const std::string line = in["line"].as<const char *>();
  if (line.size() > 512) return q.error(400, "invalid", "That command line is too long.");
  const std::string shown = "> " + console::redacted(line);
  logtee::append(logring::Src::Web, 'I', shown.data(), shown.size());
  console::CappedOut out(OUTPUT_MAX);
  const bool known = console::run(line, out);
  JsonDocument d;
  d["ok"] = known;
  d["text"] = out.text;
  d["truncated"] = out.truncated;
  return q.json(200, d);
}

esp_err_t getLog(web::Req &q) {
  long long since = 0, max = LOG_DEFAULT;
  q.query().getInt("since", &since);
  q.query().getInt("max", &max);
  if (since < 0) since = 0;
  if (max < 1) max = 1;
  if (max > LOG_MAX) max = LOG_MAX;
  // A cursor from before a restart is past the newest line: start again from the oldest.
  const uint32_t newest = logtee::lastSeq();
  const bool restarted = (unsigned long long)since > newest;
  if (restarted) since = 0;
  std::string lines;
  const logring::ReadResult rr = logtee::read((uint32_t)since, (size_t)max, [&](const logring::Line &x) {
    char head[96];
    snprintf(head, sizeof head, "%s{\"seq\":%lu,\"ms\":%lu,\"src\":\"%s\",\"lvl\":\"%c\",\"text\":\"",
             lines.empty() ? "" : ",", (unsigned long)x.seq, (unsigned long)x.ms, logring::srcName(x.src), x.level);
    lines += head;
    webutil::jsonEscape(&lines, x.text, x.len);
    lines += "\"}";
  });
  const uint32_t last = rr.lines ? rr.lastSeq : (uint32_t)since;
  std::string s = "{\"lines\":[" + lines + "],\"last\":" + std::to_string(last) + ",\"newest\":" +
                  std::to_string(logtee::lastSeq()) + ",\"gap\":" + (rr.gap || restarted ? "true" : "false") + "}";
  return q.json(200, std::move(s));
}

}  // namespace

void beginConsole() {
  web::on(HTTP_GET, "/api/console/commands", getCommands);
  web::on(HTTP_POST, "/api/console", postConsole, web::ASYNC);
  web::on(HTTP_GET, "/api/log", getLog);
  webui::addPage({"console", "Console", "Live messages from the drive, and a command line for advanced use.", "console",
                  "pages/console.js", 70, "console"});
}

}  // namespace api
