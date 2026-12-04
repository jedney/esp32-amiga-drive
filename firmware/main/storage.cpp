// storage.cpp - see storage.h.
#include "storage.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <ArduinoJson.h>
#include "JsonAlloc.h"
#include <deque>
#include <memory>
#include <mutex>

#include "app.h"
#include "console.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "label_store.h"
#include "library_store.h"
#include "media.h"
#include "sdcard.h"
#include "settings_nvs.h"
#include "web_ws.h"

namespace storage {

using std::string;

Resolved resolve(const string &path) {
  Resolved r;
  r.volume = storepath::volumeOf(path);
  r.vfs = storepath::vfsPath(path, media::mountPoint(), sdcard::MOUNT);
  return r;
}

bool exists(const string &path) { return fileSize(path) >= 0; }

long fileSize(const string &path) {
  const Resolved r = resolve(path);
  if (r.vfs.empty()) return -1;
  struct stat st;
  if (r.volume == Volume::Sd) {
    sdcard::Busy b;
    if (!b) return -1;
    return stat(r.vfs.c_str(), &st) == 0 ? (S_ISDIR(st.st_mode) ? 0 : (long)st.st_size) : -1;
  }
  return stat(r.vfs.c_str(), &st) == 0 ? (S_ISDIR(st.st_mode) ? 0 : (long)st.st_size) : -1;
}

bool makeDirs(const string &dir) {
  const Resolved r = resolve(dir);
  if (r.vfs.empty()) return false;
  std::unique_ptr<sdcard::Busy> b;
  if (r.volume == Volume::Sd) {
    b.reset(new sdcard::Busy);
    if (!*b) return false;
  }
  const string rel(storepath::relPath(dir));
  const string base = r.vfs.substr(0, r.vfs.size() - rel.size());
  bool ok = true;
  for (size_t i = 1; i <= rel.size(); i++) {
    if (i < rel.size() && rel[i] != '/') continue;
    const string p = base + rel.substr(0, i);
    struct stat st;
    if (stat(p.c_str(), &st) == 0) continue;
    ok = mkdir(p.c_str(), 0775) == 0 || errno == EEXIST;
  }
  return ok;
}

string imagesDir(Volume v) { return v == Volume::Sd ? sdcard::folder("images") : "/images"; }
string labelsDir(Volume v) { return v == Volume::Sd ? sdcard::folder("labels") : "/labels"; }

Volume targetFor(Kind k, string *err) {
  const string mode = settings::registry().get(k == Kind::Images ? "storage.images" : "storage.labels");
  const bool sd = sdcard::mounted();
  if (mode == "internal") return Volume::Internal;
  if (mode == "sd") {
    if (sd) return Volume::Sd;
    if (err)
      *err = "The SD card isn't in. Put it in, or choose the drive's own memory in Storage settings.";
    return Volume::None;
  }
  return sd ? Volume::Sd : Volume::Internal;
}

Space internalSpace() {
  Space s;
  size_t total = 0, used = 0;
  if (esp_littlefs_info("spiffs", &total, &used) == ESP_OK) {
    s.totalB = total;
    s.usedB = used;
    s.freeB = total > used ? total - used : 0;
  }
  return s;
}

// ------------------------------------------------------------------ jobs
namespace {

std::mutex jm;
std::deque<Job> queue;    // queued; the front one may be running
std::deque<Job> finished;  // newest last, at most 16
uint32_t nextId = 1, nextBatch = 1;
uint32_t cancelId = 0;
TaskHandle_t jobsTaskHandle = nullptr;  // made at the first job, then kept: it waits for work

struct Pending {
  uint32_t id;
  string diskId;  // or the collection id of a label
  Volume to;
  bool label;
};
std::deque<Pending> work;  // what the task does, in order (same order as queue)

void send(const Job &j) {
  JsonDoc d;
  d["t"] = "job";
  d["id"] = j.id;
  d["kind"] = j.kind;
  d["state"] = j.state;
  d["pct"] = j.total ? (int)(j.done * 100 / j.total) : (j.state == "done" ? 100 : 0);
  d["msg"] = j.message;
  d["diskId"] = j.diskId;
  d["what"] = j.what;
  d["name"] = j.name;
  d["from"] = j.from;
  d["to"] = j.to;
  d["path"] = j.path;
  d["done"] = j.done;
  d["total"] = j.total;
  d["batch"] = j.batch;
  d["k"] = j.k;
  d["n"] = j.n;
  string s;
  serializeJson(d, s);
  webws::broadcast("job", s);
}

Job *findQueued(uint32_t id) {
  for (Job &j : queue)
    if (j.id == id) return &j;
  return nullptr;
}

void jobsTask(void *) {
  for (;;) {
    Pending p;
    Job snapshot;
    {
      std::unique_lock<std::mutex> l(jm);
      if (work.empty()) {
        l.unlock();
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // enqueue() gives one after adding work
        continue;
      }
      p = work.front();
      Job *j = findQueued(p.id);
      j->state = "running";
      snapshot = *j;
    }
    send(snapshot);
    uint32_t lastSend = 0;
    string newPath;
    bool stopped = false;
    const library::Result r = p.label ? labels::move(p.diskId, p.to, &newPath) : libstore::moveDisk(
        p.diskId, p.to,
        [&](uint64_t done, uint64_t total) {
          Job copy;
          bool cancelled;
          {
            std::lock_guard<std::mutex> l(jm);
            Job *j = findQueued(p.id);
            j->done = done;
            j->total = total;
            cancelled = cancelId == p.id;
            copy = *j;
          }
          if (millis() - lastSend >= 250 || done == total) {
            lastSend = millis();
            send(copy);
          }
          return !cancelled;
        },
        &newPath, &stopped);
    Job fin;
    {
      std::lock_guard<std::mutex> l(jm);
      Job *j = findQueued(p.id);
      j->state = r.ok() ? "done" : stopped ? "cancelled" : "failed";
      if (r.ok())
        j->path = newPath, j->done = j->total = 1,
        j->message = j->name + (p.label ? "'s label" : "") + (p.to == Volume::Sd ? " is now on the SD card." : " is now in the drive's memory.");
      else j->message = j->state == "cancelled" ? "Stopped: " + j->name + " stays where it was." : r.message;
      if (cancelId == p.id) cancelId = 0;
      fin = *j;
      queue.erase(queue.begin());
      work.pop_front();
      finished.push_back(fin);
      while (finished.size() > 16) finished.pop_front();
    }
    CONSOLE.printf("storage: move %s (%s): %s\n", fin.name.c_str(), fin.diskId.c_str(), fin.message.c_str());
    send(fin);
  }
}

const char *volText(Volume v) { return v == Volume::Sd ? "sd" : "internal"; }

}  // namespace

uint32_t newBatch() {
  std::lock_guard<std::mutex> l(jm);
  return nextBatch++;
}

static uint32_t enqueue(const string &diskId, Volume to, bool label, string *err, uint32_t batch, int k, int n);

uint32_t queueLabelMove(const string &collId, Volume to, string *err, uint32_t batch, int k, int n) {
  return enqueue(collId, to, true, err, batch, k, n);
}

uint32_t queueMove(const string &diskId, Volume to, string *err, uint32_t batch, int k, int n) {
  return enqueue(diskId, to, false, err, batch, k, n);
}

static uint32_t enqueue(const string &diskId, Volume to, bool label, string *err, uint32_t batch, int k, int n) {
  string name, from;
  const library::Result c = label ? labels::checkMove(diskId, to, &name, &from) : libstore::checkMove(diskId, to, &name, &from);
  if (!c.ok()) {
    if (err) *err = c.message;
    return 0;
  }
  std::lock_guard<std::mutex> l(jm);
  for (const Pending &p : work)
    if (p.diskId == diskId && p.label == label) {
      if (err) *err = name + (label ? "'s label is already being moved." : " is already being moved.");
      return 0;
    }
  Job j;
  j.id = nextId++;
  j.kind = "move";
  j.what = label ? "label" : "disk";
  j.state = "queued";
  j.diskId = diskId;
  j.name = name;
  j.from = from;
  j.to = volText(to);
  j.batch = batch;
  j.k = k;
  j.n = n;
  queue.push_back(j);
  work.push_back({j.id, diskId, to, label});
  if (!jobsTaskHandle) {
    // Made once and kept (a task with a PSRAM stack can't delete itself safely). Its stack is in PSRAM: the copy's
    // flash writes are fine from it with XIP from PSRAM (CLAUDE.md "PSRAM stacks and flash").
    // 10 KB: a move between the volumes (FAT, LittleFS, the library journal, the job messages) used
    // up to ~6.1 KB, which left 68 bytes of the 6 KB it had until 0.139 (internal then; the same depth).
    if (xTaskCreatePinnedToCoreWithCaps(jobsTask, "jobs", 10240, nullptr, 1, &jobsTaskHandle, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
      jobsTaskHandle = nullptr;
      queue.pop_back();
      work.pop_back();
      if (err) *err = "The drive is short of memory. Try again in a moment.";
      return 0;
    }
  } else {
    xTaskNotifyGive(jobsTaskHandle);
  }
  return j.id;
}

std::vector<Job> jobs() {
  std::lock_guard<std::mutex> l(jm);
  std::vector<Job> v(queue.begin(), queue.end());
  for (auto it = finished.rbegin(); it != finished.rend(); ++it) v.push_back(*it);
  return v;
}

bool cancel(uint32_t id) {
  std::lock_guard<std::mutex> l(jm);
  for (size_t i = 0; i < queue.size(); i++) {
    if (queue[i].id != id) continue;
    if (queue[i].state == "running") {
      cancelId = id;
      return true;
    }
    Job j = queue[i];
    j.state = "cancelled";
    j.message = "Stopped: " + j.name + " stays where it was.";
    queue.erase(queue.begin() + i);
    work.erase(work.begin() + i);
    finished.push_back(j);
    while (finished.size() > 16) finished.pop_front();
    send(j);
    return true;
  }
  return false;
}

bool busy() {
  std::lock_guard<std::mutex> l(jm);
  return !queue.empty();
}

// ------------------------------------------------------------------ console, settings
namespace {

bool cmdStorage(const console::Args &a, console::Out &out) {
  if (a.size() == 1) {
    const Space s = internalSpace();
    out.printf("internal: %.2f MB of %.2f MB used, %.2f MB free\n", s.usedB / 1048576.0, s.totalB / 1048576.0,
               s.freeB / 1048576.0);
    const sdcard::Info i = sdcard::info();
    if (i.mounted) out.printf("sd: %.2f GB of %.2f GB free (%s)\n", i.freeB / 1e9, i.totalB / 1e9, i.fs.c_str());
    else out.printf("sd: %s\n", i.ejected ? "safely removed" : i.present ? i.error.c_str() : "no card");
    string err;
    const Volume v = targetFor(Kind::Images, &err);
    out.printf("new disk images go to: %s (storage.images = %s)%s%s\n", v == Volume::None ? "nowhere" : volText(v),
               settings::registry().get("storage.images").c_str(), err.empty() ? "" : ": ", err.c_str());
    for (const Job &j : jobs())
      out.printf("  job %lu %s %s %s -> %s: %s %s\n", (unsigned long)j.id, j.kind.c_str(), j.name.c_str(),
                 j.from.c_str(), j.to.c_str(), j.state.c_str(), j.message.c_str());
    return true;
  }
  if (a[1] == "move" && a.size() == 4) {
    Volume v;
    if (!storepath::parseVolume(a[3], &v)) return false;
    string err;
    const uint32_t id = queueMove(a[2], v, &err);
    if (id) out.printf("  job %lu queued: moving %s to %s (progress in the log)\n", (unsigned long)id, a[2].c_str(), a[3].c_str());
    else out.printf("  ! %s\n", err.c_str());
    return true;
  }
  if (a[1] == "cancel" && a.size() == 3) {
    out.println(cancel((uint32_t)atol(a[2].c_str())) ? "  stopping" : "  ! no such job");
    return true;
  }
  return false;
}

void registerSettings() {
  settings::Registry &r = settings::registry();
  const settings::Options where = {
      {"auto", "Automatic", "The SD card when it's in, otherwise the drive's own memory."},
      {"internal", "Drive memory", "Always the drive's own memory."},
      {"sd", "SD card", "Always the SD card. Saving fails while it's out."}};
  settings::Def d;
  d.key = "storage.images";
  d.label = "New disk images go to";
  d.tip = "Where new disk images are saved. Auto uses the SD card when it's in, otherwise the drive's own memory.";
  d.type = settings::Type::Enum;
  d.def = "auto";
  d.options = where;
  d.order = 1;
  r.add(d);
  d.key = "storage.labels";
  d.label = "New label pictures go to";
  d.tip = "Where label pictures are saved. Auto uses the SD card when it's in, otherwise the drive's own memory.";
  d.order = 2;
  r.add(d);
}

}  // namespace

void begin() {
  registerSettings();
  console::add({"storage", "[move <disk id> sd|internal | cancel <job>]",
                "both volumes' space, where new images go, and the move jobs; move a disk's file to the other volume",
                "Space on the drive and the SD card, and moving disk images between them.", "storage", 0, cmdStorage});
}

}  // namespace storage
