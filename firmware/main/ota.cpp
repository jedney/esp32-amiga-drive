// ota.cpp - see ota.h.
//
// IDF reads and writes the OTA data partition (which slot boots, and its state) through a flash
// mapping, and checks a written image through one too. Flash may be mapped only from a task whose
// stack is in internal RAM (CLAUDE.md: the cache is frozen meanwhile), and the web server, its
// workers and most of our tasks have their stacks in PSRAM. So every call that touches the OTA
// data or verifies an image runs in a short-lived helper task with an internal stack (inInternal),
// and the slots' state is read once at start-up and after each change, then served from a copy.
#include "ota.h"

#include <esp_app_desc.h>
#include <esp_app_format.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <freertos/idf_additions.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <nvs.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <mutex>

#include "JsonAlloc.h"
#include "app.h"
#include "backup.h"
#include "console.h"
#include "gw_device.h"
#include "library_store.h"
#include "media.h"

namespace ota {

namespace {

using std::string;

constexpr size_t CHUNK = 16 * 1024;
constexpr uint32_t HELPER_STACK = 8192;          // esp_image_verify and the OTA data writes
const char *const DISMISS_KEY = "ota.dismissed";  // NVS (namespace "ard"): "<slot> <version>" of a dismissed rollback

// What status() shows, read by refresh() (an internal stack).
struct Slots {
  string running, state, other, otherState, otherVersion, badSlot, badVersion;
  bool otherValid = false;
  uint32_t maxBytes = 0;
};
std::mutex stMtx;
Slots slots;
string checkState;  // the self-check: "", "waiting", "passed", "failed: <why>"
string dismissed;   // DISMISS_KEY's value

string field(const char *p, size_t n) {
  size_t k = 0;
  while (k < n && p[k]) k++;
  return string(p, k);
}

string versionOf(const esp_partition_t *p, bool *valid = nullptr) {
  esp_app_desc_t d;
  const bool ok = p && esp_ota_get_partition_description(p, &d) == ESP_OK;
  if (valid) *valid = ok;
  return ok ? field(d.version, sizeof d.version) : "";
}

const char *stateName(esp_ota_img_states_t s) {
  switch (s) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "checking";
    case ESP_OTA_IMG_VALID: return "confirmed";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    default: return "flashed";  // written over USB: nothing to confirm
  }
}

// Runs fn in a helper task with its stack in internal RAM, and waits for it. False (fn not run)
// when there isn't the RAM for the stack.
bool inInternal(const std::function<void()> &fn) {
  struct Ctx {
    const std::function<void()> *fn;
    SemaphoreHandle_t done;
  } c{&fn, xSemaphoreCreateBinary()};
  if (!c.done) return false;
  const BaseType_t ok = xTaskCreatePinnedToCore(
      [](void *a) {
        Ctx *x = (Ctx *)a;
        (*x->fn)();
        xSemaphoreGive(x->done);
        vTaskDelete(nullptr);
      },
      "otaop", HELPER_STACK, &c, uxTaskPriorityGet(nullptr), nullptr, 1);
  if (ok == pdPASS) xSemaphoreTake(c.done, portMAX_DELAY);
  vSemaphoreDelete(c.done);
  return ok == pdPASS;
}

// Reads the slots' state. Maps flash: call it on an internal stack.
void refreshNow() {
  Slots s;
  const esp_partition_t *run = esp_ota_get_running_partition();
  const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
  s.running = run ? run->label : "";
  esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
  if (run) esp_ota_get_state_partition(run, &st);
  s.state = stateName(st);
  s.other = other ? other->label : "";
  s.otherVersion = versionOf(other, &s.otherValid);
  esp_ota_img_states_t ost;
  s.otherState = other && esp_ota_get_state_partition(other, &ost) == ESP_OK ? stateName(ost) : "empty";
  if (const esp_partition_t *bad = esp_ota_get_last_invalid_partition()) {
    s.badSlot = bad->label;
    s.badVersion = versionOf(bad);
  }
  s.maxBytes = other ? other->size : 0;
  std::lock_guard<std::mutex> l(stMtx);
  slots = s;
}

void refresh() { inInternal(refreshNow); }

string nvsGet(const char *key) {
  nvs_handle_t h;
  string v;
  if (nvs_open("ard", NVS_READONLY, &h) != ESP_OK) return v;
  size_t n = 0;
  if (nvs_get_str(h, key, nullptr, &n) == ESP_OK && n > 1) {
    v.resize(n);
    nvs_get_str(h, key, &v[0], &n);
    v.resize(n - 1);
  }
  nvs_close(h);
  return v;
}

void nvsSet(const char *key, const string &v) {
  nvs_handle_t h;
  if (nvs_open("ard", NVS_READWRITE, &h) != ESP_OK) return;
  nvs_set_str(h, key, v.c_str());
  nvs_commit(h);
  nvs_close(h);
}

// The web server answers GET /api/info on 127.0.0.1 with this firmware's version.
bool webAnswers(string *why) {
  const int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s < 0) {
    *why = "no socket";
    return false;
  }
  timeval tv = {5, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(80);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  string reply;
  if (connect(s, (sockaddr *)&a, sizeof a) != 0) {
    *why = "the web server didn't accept a connection";
  } else {
    static const char REQ[] = "GET /api/info HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    if (send(s, REQ, sizeof REQ - 1, 0) != (int)(sizeof REQ - 1)) *why = "the request couldn't be sent";
    char buf[512];
    for (int k; why->empty() && reply.size() < 4096 && (k = recv(s, buf, sizeof buf, 0)) > 0;) reply.append(buf, (size_t)k);
  }
  close(s);
  if (!why->empty()) return false;
  const string fw = string("\"fw\":\"") + esp_app_get_description()->version + "\"";
  if (reply.compare(0, 12, "HTTP/1.1 200") != 0 || reply.find(fw) == string::npos) {
    *why = "the web server's answer was wrong (" + reply.substr(0, reply.find('\r')) + ")";
    return false;
  }
  return true;
}

void selfCheckTask(void *) {
  const string v = esp_app_get_description()->version;
  while (millis() < CONFIRM_AFTER_MS) delay(500);
  string why;
  if (!media::storageOk()) why = "the drive's storage didn't mount";
  else if (!libstore::stats().saved) why = "the library didn't load (" + libstore::stats().problem + ")";
  else if (!gwdev::usbStarted()) why = "USB didn't start";
  else webAnswers(&why);
#ifdef ARD_TEST_FAIL_SELFCHECK
  if (why.empty()) why = "ARD_TEST_FAIL_SELFCHECK (a test build)";
#endif
  if (why.empty()) {
    esp_err_t e = ESP_FAIL;
    inInternal([&] { e = esp_ota_mark_app_valid_cancel_rollback(); });
    CONSOLE.printf("ota: firmware %s confirmed%s\n", v.c_str(), e == ESP_OK ? "" : " (marking it failed)");
    {
      std::lock_guard<std::mutex> l(stMtx);
      checkState = "passed";
    }
    refresh();
  } else {
    CONSOLE.printf("  ! ota: firmware %s failed its self-check: %s. Going back to the previous version.\n", v.c_str(),
                   why.c_str());
    {
      std::lock_guard<std::mutex> l(stMtx);
      checkState = "failed: " + why;
    }
    delay(500);  // the log line reaches the console
    if (!libstore::isFrozen()) libstore::savePending();
    inInternal([] { esp_ota_mark_app_invalid_rollback_and_reboot(); });
    CONSOLE.println("  ! ota: going back failed: restarting");
    esp_restart();  // the bootloader goes back to the previous slot: this one never confirmed
  }
  vTaskDeleteWithCaps(nullptr);
}

bool cmdOta(const console::Args &a, console::Out &out) {
  if (a[1] == "rollback") {
    const string err = bootOther();
    if (!err.empty()) {
      out.printf("%s\n", err.c_str());
      return true;
    }
    out.println("The other firmware starts after this restart.");
    backup::restartSoon(500);
    return true;
  }
  if (a.size() > 1) return false;
  JsonDoc d;
  status(d.to<JsonObject>());
  out.printf("firmware %s in %s (%s)", d["version"].as<const char *>(), d["running"].as<const char *>(),
             d["state"].as<const char *>());
  if (!d["check"].isNull()) out.printf(", self-check %s", d["check"].as<const char *>());
  out.println();
  if (d["other"]["valid"]) out.printf("  %s holds %s (%s)\n", d["other"]["slot"].as<const char *>(),
                                      d["other"]["version"].as<const char *>(), d["other"]["state"].as<const char *>());
  else out.printf("  %s holds no firmware\n", d["other"]["slot"].as<const char *>());
  if (!d["rolledBack"].isNull())
    out.printf("  the last update (%s in %s) didn't start properly, so the drive went back\n",
               d["rolledBack"]["version"].as<const char *>(), d["rolledBack"]["slot"].as<const char *>());
  return true;
}

}  // namespace

void begin() {
  dismissed = nvsGet(DISMISS_KEY);
  refreshNow();  // the main task: an internal stack
  console::add({"ota", "[rollback]", "firmware slots and update state; rollback: start the other slot's firmware",
                "Show which firmware runs and what the other slot holds.", "system", 0, cmdOta});
}

void startSelfCheck() {
  {
    std::lock_guard<std::mutex> l(stMtx);
    if (slots.state != "checking") return;
    checkState = "waiting";
  }
  CONSOLE.printf("ota: new firmware %s: confirming it after %lu s if all is well\n", esp_app_get_description()->version,
                 (unsigned long)(CONFIRM_AFTER_MS / 1000));
  xTaskCreatePinnedToCoreWithCaps(selfCheckTask, "otacheck", 6144, nullptr, 1, nullptr, 1, MALLOC_CAP_SPIRAM);
}

void status(JsonObject o) {
  std::lock_guard<std::mutex> l(stMtx);
  o["running"] = slots.running;
  o["version"] = esp_app_get_description()->version;
  o["state"] = slots.state;
  if (checkState.empty()) o["check"] = nullptr;
  else o["check"] = checkState;
  JsonObject ot = o["other"].to<JsonObject>();
  ot["slot"] = slots.other;
  ot["valid"] = slots.otherValid;
  if (slots.otherValid) ot["version"] = slots.otherVersion;
  else ot["version"] = nullptr;
  ot["state"] = slots.otherState;
  if (!slots.badSlot.empty() && dismissed != slots.badSlot + " " + slots.badVersion) {
    JsonObject r = o["rolledBack"].to<JsonObject>();
    r["slot"] = slots.badSlot;
    r["version"] = slots.badVersion;
  } else {
    o["rolledBack"] = nullptr;
  }
  o["maxBytes"] = slots.maxBytes;
}

void dismissRollback() {
  string v;
  {
    std::lock_guard<std::mutex> l(stMtx);
    if (slots.badSlot.empty()) return;
    v = slots.badSlot + " " + slots.badVersion;
    dismissed = v;
  }
  nvsSet(DISMISS_KEY, v);
}

string checkHeader(const uint8_t *p, size_t n, Desc *out) {
  const char *notOurs = "This file isn't firmware for this drive. Use esp32-amiga-drive.bin from the firmware build.";
  if (n < HEADER_BYTES || p[0] != ESP_IMAGE_HEADER_MAGIC) return notOurs;
  const esp_image_header_t *h = (const esp_image_header_t *)p;
  if (h->chip_id != ESP_CHIP_ID_ESP32S3) return "This firmware is for a different kind of ESP32, not this drive's ESP32-S3.";
  const esp_app_desc_t *d = (const esp_app_desc_t *)(p + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
  if (d->magic_word != ESP_APP_DESC_MAGIC_WORD) return notOurs;
  Desc x;
  x.version = field(d->version, sizeof d->version);
  x.project = field(d->project_name, sizeof d->project_name);
  x.date = field(d->date, sizeof d->date);
  x.time = field(d->time, sizeof d->time);
  x.idf = field(d->idf_ver, sizeof d->idf_ver);
  if (out) *out = x;
  if (x.project != esp_app_get_description()->project_name) return notOurs;
  return "";
}

int compareVersions(const string &a, const string &b) {
  size_t i = 0, j = 0;
  while (i < a.size() || j < b.size()) {
    char *ea, *eb;
    const unsigned long x = i < a.size() ? strtoul(a.c_str() + i, &ea, 10) : 0;
    const unsigned long y = j < b.size() ? strtoul(b.c_str() + j, &eb, 10) : 0;
    if (x != y) return x < y ? -1 : 1;
    i = i < a.size() ? (size_t)(ea - a.c_str()) : a.size();
    j = j < b.size() ? (size_t)(eb - b.c_str()) : b.size();
    // Skip the separator (or anything that isn't a digit) on both.
    while (i < a.size() && (a[i] < '0' || a[i] > '9')) i++;
    while (j < b.size() && (b[j] < '0' || b[j] > '9')) j++;
  }
  return 0;
}

string update(const uint8_t *first, size_t head, size_t total, const Reader &read, string *from, string *to,
              int *status, const std::function<void(size_t, size_t)> &progress) {
  *status = 400;
  const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
  if (!next) {
    *status = 500;
    return "The drive has no second firmware slot, so it can't be updated from the browser.";
  }
  if (total > next->size) {
    *status = 413;
    return "This file is bigger than the drive's firmware slot (3 MB), so it isn't firmware for this drive.";
  }
  Desc d;
  const string bad = checkHeader(first, head, &d);
  if (!bad.empty()) return bad;
  *from = esp_app_get_description()->version;
  *to = d.version;
  esp_ota_handle_t h = 0;
  esp_err_t e = ESP_ERR_NO_MEM;
  // esp_ota_begin reads the OTA data (is the running firmware still being checked?).
  inInternal([&] { e = esp_ota_begin(next, OTA_WITH_SEQUENTIAL_WRITES, &h); });
  if (e == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
    *status = 409;
    return "The drive is still checking its last update (it takes 30 seconds after it starts). Try again in a moment.";
  }
  if (e != ESP_OK) {
    *status = 500;
    return string("The update couldn't start (") + esp_err_to_name(e) + ").";
  }
  const uint32_t t0 = millis();
  // Writes (and the sequential erases) are flash writes, allowed from this task's stack.
  e = esp_ota_write(h, first, head);
  size_t done = head;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  string err;
  bool cut = false;
  if (!buf) err = "The drive is short of memory. Try again in a moment.";
  uint32_t last = 0;
  while (err.empty() && e == ESP_OK && done < total) {
    const int k = read(buf, std::min(CHUNK, total - done));
    if (k <= 0) {
      err = "The upload stopped before all of the firmware arrived. Nothing was changed.";
      cut = true;
      break;
    }
    e = esp_ota_write(h, buf, (size_t)k);
    done += (size_t)k;
    if (progress && millis() - last >= 250) {
      last = millis();
      progress(done, total);
    }
  }
  heap_caps_free(buf);
  if (err.empty() && e != ESP_OK) err = string("Writing the firmware failed (") + esp_err_to_name(e) + ").";
  if (!err.empty()) {
    esp_ota_abort(h);
    *status = cut ? 400 : 500;
    return err;
  }
  // The image's check (SHA-256) maps flash, and so does choosing the boot slot.
  string verdict;
  inInternal([&] {
    e = esp_ota_end(h);
    if (e == ESP_ERR_OTA_VALIDATE_FAILED) {
      *status = 400;
      verdict = "The file is damaged: its checksum doesn't match. Download or build it again. Nothing was changed.";
      return;
    }
    if (e != ESP_OK) {
      *status = 500;
      verdict = string("The firmware couldn't be checked (") + esp_err_to_name(e) + ").";
      return;
    }
    esp_app_desc_t nd;
    if (esp_ota_get_partition_description(next, &nd) != ESP_OK ||
        field(nd.project_name, sizeof nd.project_name) != esp_app_get_description()->project_name) {
      *status = 400;
      verdict = "This file isn't firmware for this drive. Nothing was changed.";
      return;
    }
    e = esp_ota_set_boot_partition(next);
    if (e != ESP_OK) {
      *status = 500;
      verdict = string("The new firmware couldn't be chosen to start (") + esp_err_to_name(e) + ").";
    }
  });
  if (!verdict.empty()) return verdict;
  refresh();
  if (progress) progress(total, total);
  CONSOLE.printf("ota: firmware %s written to %s in %lu ms (%u bytes); it starts after the restart\n", to->c_str(),
                 next->label, (unsigned long)(millis() - t0), (unsigned)total);
  *status = 200;
  return "";
}

string bootOther() {
  const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
  bool valid = false;
  const string v = versionOf(other, &valid);
  if (!valid) return "The other firmware slot is empty.";
  esp_app_desc_t d;
  esp_ota_get_partition_description(other, &d);
  if (field(d.project_name, sizeof d.project_name) != esp_app_get_description()->project_name)
    return "The other slot doesn't hold firmware for this drive.";
  esp_err_t e = ESP_ERR_NO_MEM;
  inInternal([&] { e = esp_ota_set_boot_partition(other); });
  if (e != ESP_OK) return "The firmware in the other slot can't start (" + string(esp_err_to_name(e)) + ").";
  CONSOLE.printf("ota: %s (firmware %s) starts after the restart\n", other->label, v.c_str());
  return "";
}

}  // namespace ota
