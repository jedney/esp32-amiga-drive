// unattend.cpp - see unattend.h.
#include "unattend.h"

#include <esp_app_desc.h>
#include <esp_system.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include "JsonAlloc.h"
#include "StoragePaths.h"
#include "app.h"
#include "console.h"
#include "media.h"
#include "net.h"
#include "sdcard.h"
#include "settings_nvs.h"
#include "web.h"

namespace unattend {

namespace {

using std::string;

const char *const INI = "sd:/unattend.ini";        // the root of the card (not <sd.root>)
const char *const LOG = "sd:/unattend.log";
const char *const REPORT = "/unattend-report.json";  // the drive's memory, outside /db (a library reset clears that)
constexpr size_t MAX_INI = 64 * 1024;

std::atomic<bool> ignored{false};  // this start found a file on a drive already set up
std::mutex repMtx;
string lastReport;                 // the console's copy of the report

// The instructions at the top of every unattend.ini (and of firmware/unattend-example.ini).
const char *const HEADER[] = {
    "Retro Amiga Drive: unattended setup (unattend.ini)",
    "",
    "These are the settings for a Retro Amiga Drive. A drive that hasn't been set up yet reads this",
    "file from its SD card when it starts, applies the settings, and restarts.",
    "",
    "How to use it:",
    "  1. Open this file in a text editor (Notepad, TextEdit, ...).",
    "  2. Replace every {PASSWORD} in [secrets] below with the real password or key. A line that",
    "     starts with # is left out: remove the # to set that one too, or leave it.",
    "  3. Change any other setting you want. Settings still at their defaults have a # in front:",
    "     remove the # and change the value to set one.",
    "  4. Save the file as unattend.ini, as plain text, in the root folder (not in a folder) of a",
    "     freshly formatted FAT32 SD card.",
    "  5. Put the card in a drive that hasn't been set up (a new drive, or one after Maintenance >",
    "     Factory reset > Settings only), then switch the drive on. It restarts by itself when done.",
    "",
    "WARNING: when the settings have been applied, the drive FORMATS THE SD CARD. Everything on the",
    "card is erased, this file and its passwords too. Use a blank card, or copy what you need off it",
    "first.",
    "",
    "If anything in this file is wrong, the drive changes nothing and leaves the card as it is, and",
    "writes what's wrong (with line numbers) to unattend.log beside this file. Fix it and switch the",
    "drive on again. A drive that has already been set up ignores this file and warns about it:",
    "delete the file then, as it may hold passwords.",
    "",
    "How to write values: one setting per line, as key = value. A line starting with # or ; is a",
    "comment (a # later in a line is part of the value, so passwords may contain it). Switches are",
    "on or off; numbers as digits; a choice as one of the values listed above it; text as it is",
    "(\"quotes\" keep spaces at its ends); lists as items separated by commas.",
};

string isoNow() {
  if (!net::timeValid()) return "";
  const time_t t = time(nullptr);
  struct tm g;
  gmtime_r(&t, &g);
  char b[24];
  strftime(b, sizeof b, "%Y-%m-%d %H:%M UTC", &g);
  return b;
}

// Reads a whole file from the card (at most `limit`); false if it isn't there or is too big.
bool readCard(const string &path, string *out, bool *tooBig) {
  *tooBig = false;
  sdcard::Busy busy;
  if (!busy) return false;
  FILE *f = fopen(media::fullPath(path).c_str(), "rb");
  if (!f) return false;
  char buf[1024];
  size_t n;
  out->clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
    out->append(buf, n);
    if (out->size() > MAX_INI) {
      *tooBig = true;
      break;
    }
  }
  fclose(f);
  return true;
}

bool writeFile(const string &path, const string &text) {
  std::unique_ptr<sdcard::Busy> busy;
  if (storepath::volumeOf(path) == storepath::Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return false;
  }
  FILE *f = fopen(media::fullPath(path).c_str(), "wb");
  if (!f) return false;
  bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
  ok = fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
  ok = fclose(f) == 0 && ok;
  if (busy) sdcard::noteWritten();
  return ok;
}

void saveReport(bool ok, const string &message, const std::vector<string> &applied, const std::vector<string> &errors,
                bool formatted) {
  JsonDoc d;
  d["ok"] = ok;
  d["message"] = message;
  d["fw"] = esp_app_get_description()->version;
  JsonArray a = d["applied"].to<JsonArray>();
  for (const string &k : applied) a.add(k);
  JsonArray e = d["errors"].to<JsonArray>();
  for (const string &x : errors) e.add(x);
  d["formatted"] = formatted;
  string text;
  serializeJson(d, text);
  writeFile(REPORT, text);
  std::lock_guard<std::mutex> l(repMtx);
  lastReport = text;
}

// The report, once: read and deleted.
string takeReport() {
  const string p = media::fullPath(REPORT);
  FILE *f = fopen(p.c_str(), "rb");
  if (!f) return "";
  string s;
  char b[512];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0 && s.size() < 32 * 1024) s.append(b, n);
  fclose(f);
  unlink(p.c_str());
  return s;
}

// ------------------------------------------------------------------ web
esp_err_t getIni(web::Req &q) {
  const bool example = q.query().get("example") == "1";
  const string ini = make(example);
  q.setHeader("Content-Disposition", example ? "attachment; filename=\"unattend-example.ini\""
                                             : "attachment; filename=\"unattend.ini\"");
  q.setHeader("Cache-Control", "no-store");
  return q.send(200, "text/plain; charset=utf-8", ini.data(), ini.size());
}

esp_err_t getState(web::Req &q) {
  const string r = takeReport();
  JsonDoc d;
  d["ignored"] = ignored.load();
  if (r.empty()) {
    d["report"] = nullptr;
  } else {
    JsonDoc rep;
    if (deserializeJson(rep, r)) d["report"] = nullptr;
    else d["report"] = rep;
  }
  return q.json(200, d);
}

// ------------------------------------------------------------------ console
bool cmdUnattend(const console::Args &a, console::Out &out) {
  if (a[1] == "example") {
    out.print(make(true).c_str());
    return true;
  }
  if (a.size() > 1 && a[1] != "report") return false;
  out.printf("unattend: this drive is %s; %s\n",
             settings::registry().allDefault() ? "not set up yet (every setting at its default)" : "set up",
             ignored ? "an unattend.ini on the SD card was ignored at start-up" : "no unattend.ini was ignored");
  std::lock_guard<std::mutex> l(repMtx);
  string r = lastReport;
  if (r.empty()) {
    // After a restart: the saved one (kept for the web page).
    FILE *f = fopen(media::fullPath(REPORT).c_str(), "rb");
    if (f) {
      char b[512];
      size_t n;
      while ((n = fread(b, 1, sizeof b, f)) > 0) r.append(b, n);
      fclose(f);
    }
  }
  out.printf("  last report: %s\n", r.empty() ? "none" : r.c_str());
  return true;
}

}  // namespace

string make(bool example) {
  settings::IniOptions o;
  for (const char *h : HEADER) o.header.push_back(h);
  o.example = example;
  if (!example) {
    o.header.push_back("");
    const string when = isoNow();
    o.header.push_back("Made by firmware " + string(esp_app_get_description()->version) + " from " +
                       settings::registry().get("wifi.host") + (when.empty() ? "" : " on " + when) + ".");
  }
  return settings::registry().toIni(o);
}

void atBoot() {
  if (!sdcard::mounted()) return;
  string text;
  bool tooBig = false;
  if (!readCard(INI, &text, &tooBig)) return;  // no file: the usual case
  settings::Registry &reg = settings::registry();
  if (!reg.allDefault()) {
    ignored = true;
    CONSOLE.println("  ! unattend: unattend.ini on the SD card ignored: this drive is already set up. Delete it: it "
                    "may hold passwords.");
    return;
  }
  CONSOLE.println("unattend: a drive that isn't set up, and unattend.ini on the SD card: checking it");
  settings::IniCheck c;
  if (tooBig) c.errors.push_back("The file is bigger than 64 KB, so it isn't an unattend.ini.");
  else c = reg.checkIni(settings::parseIni(text));
  if (!tooBig && c.ok() && c.values.empty()) c.errors.push_back("The file sets nothing: every setting has a # in front.");
  if (!c.ok()) {
    string log = "Retro Amiga Drive firmware " + string(esp_app_get_description()->version) +
                 ": unattend.ini was NOT applied. Nothing was changed, and the SD card was left as it is.\r\n"
                 "Fix these and switch the drive on again:\r\n\r\n";
    for (const string &e : c.errors) {
      log += e + "\r\n";
      CONSOLE.printf("  ! unattend: %s\n", e.c_str());
    }
    const bool logged = writeFile(LOG, log);
    CONSOLE.printf("  ! unattend: not applied (%u problem%s)%s\n", (unsigned)c.errors.size(), c.errors.size() == 1 ? "" : "s",
                   logged ? "; listed in unattend.log on the SD card" : "");
    saveReport(false, "unattend.ini on the SD card wasn't applied: nothing changed. What's wrong is in unattend.log beside it.",
               {}, c.errors, false);
    return;
  }
  const std::vector<string> applied = reg.applyIni(c);
  CONSOLE.printf("unattend: %u settings applied; formatting the SD card\n", (unsigned)applied.size());
  string msg;
  bool formatted = sdcard::format(&msg);
  if (!formatted) {
    CONSOLE.printf("  ! unattend: the SD card couldn't be formatted (%s): deleting unattend.ini instead\n", msg.c_str());
    sdcard::Busy busy;
    if (busy) {
      unlink(media::fullPath(INI).c_str());
      sdcard::noteWritten();
    }
  }
  char m[200];
  snprintf(m, sizeof m, "Set up from unattend.ini: %u settings applied. %s", (unsigned)applied.size(),
           formatted ? "The SD card was formatted." : "The SD card couldn't be formatted, so unattend.ini was deleted from it.");
  saveReport(true, m, applied, {}, formatted);
  CONSOLE.println("unattend: done; restarting");
  delay(500);
  esp_restart();
}

void begin() {
  web::on(HTTP_GET, "/api/settings/unattend.ini", getIni, web::ASYNC | web::MAIN_PRIO);
  web::on(HTTP_GET, "/api/unattend", getState, web::ASYNC);
  console::add({"unattend", "[report|example]",
                "unattended setup: whether this drive is set up, the last report; example: print the example file",
                "Unattended setup from unattend.ini on the SD card: its state and the last report.", "system", 0,
                cmdUnattend});
}

}  // namespace unattend
