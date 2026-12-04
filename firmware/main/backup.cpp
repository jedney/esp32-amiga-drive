// backup.cpp - see backup.h.
#include "backup.h"

#include <dirent.h>
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_littlefs.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/idf_additions.h>
#include <nvs.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "JsonAlloc.h"
#include "Library.h"
#include "StoragePaths.h"
#include "Tar.h"
#include "app.h"
#include "catalogue.h"
#include "console.h"
#include "gw_device.h"
#include "library_store.h"
#include "media.h"
#include "net.h"
#include "sdcard.h"
#include "settings_nvs.h"
#include "storage.h"
#include "web_ws.h"

namespace backup {

namespace {

using std::string;
using storepath::Volume;

constexpr size_t CHUNK = 16 * 1024;
constexpr size_t MANIFEST_MAX = 16 * 1024, SETTINGS_MAX = 64 * 1024;
constexpr uint64_t SPARE = 64 * 1024;  // free space kept on a volume
const char *const LIB_RESTORE = "/db/library.jsonl.restore";
const char *const REPORT = "/db/restore-report.json";

string S(const library::Str &s) { return string(s.data(), s.size()); }

struct PsramBuf {
  uint8_t *p;
  explicit PsramBuf(size_t n) : p((uint8_t *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) {}
  ~PsramBuf() { heap_caps_free(p); }
};

string isoOf(int64_t epoch) {
  if (epoch <= 0) return "";
  const time_t t = (time_t)epoch;
  struct tm g;
  gmtime_r(&t, &g);
  char b[24];
  strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g);
  return b;
}

int64_t nowOr(int64_t given) {
  if (net::timeValid()) return (int64_t)time(nullptr);
  return given > 1500000000 ? given : 0;
}

// ------------------------------------------------------------------ the maintenance lock
std::mutex claimMtx;
const char *claimed = nullptr;

// ------------------------------------------------------------------ tar names
// "/images/x.adf" -> "internal/images/x.adf"; "sd:/amiga/images/x.adf" -> "sd/amiga/images/x.adf".
string tarNameOf(const string &path) {
  const Volume v = storepath::volumeOf(path);
  return string(v == Volume::Sd ? "sd" : "internal") + string(storepath::relPath(path));
}
// The reverse; false for any other name.
bool pathOfTarName(const string &name, string *path) {
  Volume v;
  size_t skip;
  if (name.compare(0, 9, "internal/") == 0) {
    v = Volume::Internal;
    skip = 8;
  } else if (name.compare(0, 3, "sd/") == 0) {
    v = Volume::Sd;
    skip = 2;
  } else {
    return false;
  }
  const string rel = name.substr(skip);
  if (!storepath::checkUserPath(rel, false).empty()) return false;
  *path = storepath::onVolume(v, rel);
  return true;
}

bool under(const string &path, const string &dir) {
  return path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/';
}

// ------------------------------------------------------------------ what a backup holds
struct Item {
  string path;
  uint32_t part;
  uint64_t bytes = 0;
  bool label = false;  // a label (not its thumbnail)
};

// The files of the chosen parts that exist, with their sizes. *missing: images and labels that
// aren't there (an SD card that's out, a file gone).
std::vector<Item> collect(uint32_t parts, std::vector<string> *missing) {
  std::vector<Item> want;
  std::set<string> seen;
  libstore::read([&](const library::Library &lib) {
    if (parts & LABELS)
      for (bool trashed : {false, true})
        for (const library::Collection *c : lib.collections(trashed)) {
          if (c->label.empty()) continue;
          const string l = S(c->label);
          if (seen.insert(l).second) want.push_back({l, LABELS, 0, true});
          const string t = storepath::labelSibling(l, "thumb");
          if (seen.insert(t).second) want.push_back({t, LABELS, 0, false});
        }
    for (bool trashed : {false, true})
      for (const library::Disk *d : lib.disks(trashed)) {
        const string f = libstore::fileOf(*d);
        if (f.empty()) continue;
        const uint32_t part = storepath::volumeOf(f) == Volume::Sd ? IMAGES_SD : IMAGES_INTERNAL;
        if ((parts & part) && seen.insert(f).second) want.push_back({f, part, 0, false});
      }
  });
  std::vector<Item> have;
  for (Item &it : want) {
    const long n = storage::fileSize(it.path);
    if (n < 0) {
      // A thumbnail may not have been made yet: not worth a mention.
      if (missing && (it.part != LABELS || it.label)) missing->push_back(it.path);
      continue;
    }
    it.bytes = (uint64_t)n;
    have.push_back(it);
  }
  return have;
}

// Coalesces the tar writer's small pieces (512-byte headers) into CHUNK-sized writes.
class Buffered {
public:
  Buffered(const Sink &out, uint8_t *buf) : out_(out), buf_(buf) {}
  bool put(const uint8_t *p, size_t n) {
    while (n) {
      if (!n_ && n >= CHUNK) return out_(p, n);  // big pieces go straight through
      const size_t k = std::min(n, CHUNK - n_);
      memcpy(buf_ + n_, p, k);
      n_ += k;
      p += k;
      n -= k;
      if (n_ == CHUNK && !flush()) return false;
    }
    return true;
  }
  bool flush() {
    if (!n_) return true;
    const bool ok = out_(buf_, n_);
    n_ = 0;
    return ok;
  }

private:
  const Sink &out_;
  uint8_t *buf_;
  size_t n_ = 0;
};

// One file's contents into the open entry: the disk in the drive from its RAM copy (the Amiga's
// latest writes included), others from storage. "" or why not.
string streamFile(const Item &it, tar::Writer &w, uint8_t *buf, const std::function<void(size_t)> &advance) {
  const media::Status st = media::status();
  if (st.present && !st.loading && st.path == it.path && (uint64_t)media::blocks() * 512 == it.bytes) {
    const uint32_t change = media::changeCount(), blocks = media::blocks();
    for (uint32_t b = 0; b < blocks;) {
      uint32_t k = 0;
      for (; k < CHUNK / 512 && b < blocks; k++, b++)
        if (!media::readBlock(b, buf + k * 512)) return "The disk in the drive couldn't be read.";
      if (media::changeCount() != change) return "The disk in the drive was changed during the backup. Try again.";
      if (!w.data(buf, k * 512)) return "";
      advance(k * 512);
    }
    return "";
  }
  std::unique_ptr<sdcard::Busy> busy;
  if (storepath::volumeOf(it.path) == Volume::Sd) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return "The SD card was taken out during the backup.";
  }
  FILE *f = fopen(media::fullPath(it.path).c_str(), "rb");
  if (!f) return it.path + " changed during the backup (moved or deleted). Try again.";
  uint64_t left = it.bytes;
  string err;
  while (left && err.empty()) {
    const size_t want = (size_t)std::min<uint64_t>(left, CHUNK);
    size_t k = fread(buf, 1, want, f);
    if (k == 0) {  // shorter than when it was measured: keep the archive whole
      CONSOLE.printf("  ! backup: %s is shorter than expected; padded\n", it.path.c_str());
      memset(buf, 0, want);
      k = want;
    }
    if (!w.data(buf, k)) err = " ";  // the sink failed: the caller says why
    left -= k;
    advance(k);
  }
  fclose(f);
  return err == " " ? "" : err;
}

// ------------------------------------------------------------------ the SD card backup job
std::mutex jobMtx;
Job job_;
std::atomic<bool> cancelWanted{false};
std::atomic<uint32_t> nextJob{1};

void broadcastJob(const Job &j) {
  JsonDoc d;
  d["t"] = "job";
  d["id"] = j.id;
  d["kind"] = j.kind;
  d["state"] = j.state;
  d["name"] = j.name;
  d["msg"] = j.message;
  d["done"] = j.done;
  d["total"] = j.total;
  d["pct"] = j.total ? (int)(j.done * 100 / j.total) : (j.state == "running" ? 0 : 100);
  string s;
  serializeJson(d, s);
  webws::broadcast("job", s);
}

void setJob(const std::function<void(Job &)> &fn) {
  Job copy;
  {
    std::lock_guard<std::mutex> l(jobMtx);
    fn(job_);
    copy = job_;
  }
  broadcastJob(copy);
}

struct ToSd {
  uint32_t parts;
  int64_t now;
  string name;
};

void toSdTask(void *arg) {
  std::unique_ptr<ToSd> a((ToSd *)arg);
  const string dest = sdPath(a->name), part = dest + ".part";
  string err;
  uint64_t written = 0;
  {
    sdcard::Busy busy;
    FILE *f = busy ? fopen(media::fullPath(part).c_str(), "wb") : nullptr;
    if (!f) {
      err = busy ? "The backup file couldn't be created on the SD card." : sdcard::notIn();
    } else {
      uint32_t last = 0;
      err = write(
          a->parts, a->now,
          [&](const uint8_t *p, size_t n) {
            if (cancelWanted) return false;
            const bool ok = fwrite(p, 1, n, f) == n;
            written += ok ? n : 0;
            return ok;
          },
          [&](uint64_t done, uint64_t total) {
            if (millis() - last < 250) return;
            last = millis();
            setJob([&](Job &j) {
              j.done = done;
              j.total = total;
            });
          });
      bool ok = err.empty() && fflush(f) == 0 && fsync(fileno(f)) == 0;
      ok = fclose(f) == 0 && ok;
      if (err.empty() && !ok) err = "The backup couldn't be written to the SD card. Is it full?";
      if (cancelWanted) err = "The backup was stopped.";
      if (err.empty()) {
        unlink(media::fullPath(dest).c_str());
        if (rename(media::fullPath(part).c_str(), media::fullPath(dest).c_str()) != 0)
          err = "The backup file couldn't be renamed on the SD card.";
      }
      if (!err.empty()) unlink(media::fullPath(part).c_str());
      sdcard::noteWritten();
    }
  }
  const bool cancelled = cancelWanted.exchange(false);
  if (err.empty()) CONSOLE.printf("backup: %s saved on the SD card (%llu bytes)\n", dest.c_str(), (unsigned long long)written);
  else CONSOLE.printf("  ! backup to the SD card: %s\n", err.c_str());
  setJob([&](Job &j) {
    j.state = err.empty() ? "done" : cancelled ? "cancelled" : "failed";
    j.message = err.empty() ? "The backup " + a->name + " is saved on the SD card." : err;
    if (err.empty()) j.done = j.total;
  });
  release();
  vTaskDeleteWithCaps(nullptr);
}

// ------------------------------------------------------------------ restore
// A writer of the library journal lines that accepts every line (the merged library is written
// out whole afterwards).
struct AcceptSink : library::JournalSink {
  bool append(const string &) override { return true; }
};

library::ReplayReport replayFile(library::Library &lib, const string &path) {
  library::ReplayReport r;
  FILE *f = fopen(media::fullPath(path).c_str(), "rb");
  if (!f) {
    r.ok = false;
    r.error = "The backup's library couldn't be read back.";
    return r;
  }
  char buf[512];
  bool eof = false;
  r = lib.replay([&](string &line) {
    line.clear();
    if (eof) return false;
    for (;;) {
      if (!fgets(buf, sizeof buf, f)) {
        eof = true;
        return !line.empty();
      }
      line += buf;
      if (!line.empty() && line.back() == '\n') {
        line.pop_back();
        return true;
      }
    }
  });
  fclose(f);
  return r;
}

std::function<bool(string &)> textReader(const string &text) {
  auto pos = std::make_shared<size_t>(0);
  return [pos, &text](string &line) {
    if (*pos >= text.size()) return false;
    size_t nl = text.find('\n', *pos);
    if (nl == string::npos) nl = text.size();
    line.assign(text, *pos, nl - *pos);
    *pos = nl + 1;
    return true;
  };
}

class Restorer : public tar::Handler {
public:
  Restorer(Mode m, uint32_t parts) : mode_(m), parts_(parts) {}
  ~Restorer() override { closeFile(); }
  tar::Reader *rd = nullptr;
  int status = 400;
  string code = "bad_backup";

  // ---- tar::Handler
  bool onEntry(const tar::Entry &e) override {
    tgt_ = Target::Skip;
    mem_.clear();
    if (!sawManifest_) {
      if (e.name != "manifest.json" || !e.isFile())
        return refuse(400, "not_backup", "This isn't a backup from the drive: it doesn't start with manifest.json.");
      if (e.size > MANIFEST_MAX) return refuse(400, "not_backup", "This backup's manifest.json is far too big.");
      tgt_ = Target::Manifest;
      return true;
    }
    if (e.type == '5') return true;  // folders are made as needed
    if (!e.isFile()) {
      skip(e.name, "not an ordinary file");
      return true;
    }
    if (e.name == "settings.json") {
      if (e.size > SETTINGS_MAX) return refuse(400, "bad_backup", "This backup's settings.json is far too big.");
      tgt_ = Target::Settings;
      return true;
    }
    if (e.name == "library.jsonl") {
      storage::makeDirs("/db");
      f_ = fopen(media::fullPath(LIB_RESTORE).c_str(), "wb");
      if (!f_) return refuse(500, "storage", "The library couldn't be written to the drive's memory.");
      tgt_ = Target::Library;
      return true;
    }
    string path;
    if (!pathOfTarName(e.name, &path)) {
      skip(e.name, "not part of a drive backup");
      return true;
    }
    return startFile(path);
  }

  bool onData(const uint8_t *p, size_t n) override {
    switch (tgt_) {
      case Target::Manifest:
      case Target::Settings:
        mem_.append((const char *)p, n);
        return true;
      case Target::Library:
      case Target::File:
        if (fwrite(p, 1, n, f_) != n)
          return refuse(507, "storage", "Writing " + (tgt_ == Target::Library ? string("the library") : cur_) +
                                            " failed: is the storage full?");
        return true;
      default:
        return true;
    }
  }

  bool onEntryEnd() override {
    switch (tgt_) {
      case Target::Manifest: return manifest();
      case Target::Settings:
        settings_ = mem_;
        haveSettings_ = true;
        return true;
      case Target::Library: {
        if (!closeFile()) return refuse(507, "storage", "Writing the library failed: is the drive's memory full?");
        return library();
      }
      case Target::File: {
        if (!closeFile()) return refuse(507, "storage", "Writing " + cur_ + " failed: is the storage full?");
        if (curPart_ == LABELS) labels_ += curIsLabel_;
        else images_++;
        return true;
      }
      default: return true;
    }
  }

  void onEnd() override { ended_ = true; }

  // ---- after the whole tar arrived
  Result apply();
  void cleanup() {
    closeFile();
    for (const auto &s : staged_) {
      std::unique_ptr<sdcard::Busy> b;
      if (storepath::volumeOf(s.first) == Volume::Sd) b.reset(new sdcard::Busy);
      unlink(media::fullPath(s.first).c_str());
    }
    staged_.clear();
    unlink(media::fullPath(LIB_RESTORE).c_str());
    if (frozen_) libstore::thaw();
    frozen_ = false;
  }
  string report(bool ok, const string &message) const;
  bool ended() const { return ended_; }

private:
  enum class Target { Skip, Manifest, Settings, Library, File };

  bool refuse(int st, const char *c, const string &msg) {
    status = st;
    code = c;
    rd->fail(msg);
    return false;
  }
  void skip(const string &path, const string &why) {
    if (skipped_.size() < 200) skipped_.emplace_back(path, why);
    nSkipped_++;
  }
  bool closeFile() {
    if (!f_) return true;
    bool ok = fflush(f_) == 0 && fsync(fileno(f_)) == 0;
    ok = fclose(f_) == 0 && ok;
    f_ = nullptr;
    busy_.reset();
    return ok;
  }

  bool manifest() {
    sawManifest_ = true;
    JsonDoc m;
    if (deserializeJson(m, mem_) || !m.is<JsonObjectConst>() || !m["format"].is<int>())
      return refuse(400, "not_backup", "This isn't a backup from the drive: its manifest can't be read.");
    const int fmt = m["format"];
    if (fmt > FORMAT)
      return refuse(409, "newer_backup", "This backup was made by newer firmware (backup format " + std::to_string(fmt) +
                                             "). Update this drive's firmware first.");
    srcFw_ = m["fw"] | "";
    srcHost_ = m["host"] | "";
    srcCreated_ = m["created"] | "";
    for (JsonVariantConst p : m["parts"].as<JsonArrayConst>())
      if (string(p | "") == "secrets") srcSecrets_ = true;
    // Room for what will be written (old and new copies are both there until the end).
    const JsonObjectConst b = m["bytes"];
    uint64_t needInt = (parts_ & LIBRARY) ? (uint64_t)(b["library"] | 0.0) * 2 : 0, needSd = 0;
    if (parts_ & LABELS) {
      needInt += (uint64_t)(b["labelsInternal"] | 0.0);
      needSd += (uint64_t)(b["labelsSd"] | 0.0);
    }
    if (parts_ & IMAGES_INTERNAL) needInt += (uint64_t)(b["imagesInternal"] | 0.0);
    if (parts_ & IMAGES_SD) needSd += (uint64_t)(b["imagesSd"] | 0.0);
    const storage::Space sp = storage::internalSpace();
    if (needInt + SPARE > sp.freeB) {
      char t[200];
      snprintf(t, sizeof t,
               "There isn't room: this restore needs %.1f MB in the drive's memory and only %.1f MB is free.",
               needInt / 1048576.0, sp.freeB / 1048576.0);
      return refuse(507, "no_space", t);
    }
    if (needSd) {
      const sdcard::Info si = sdcard::info();
      if (!si.mounted) {
        warnings_.push_back("The SD card isn't in, so the backup's files for it were left out.");
      } else if (needSd + SPARE > si.freeB) {
        char t[200];
        snprintf(t, sizeof t, "There isn't room: this restore needs %.1f MB on the SD card and only %.1f MB is free.",
                 needSd / 1048576.0, si.freeB / 1048576.0);
        return refuse(507, "no_space", t);
      }
    }
    // From here on nothing else may change the library or move files.
    libstore::freeze("The drive is restoring a backup: changes wait until it has restarted.");
    frozen_ = true;
    CONSOLE.printf("restore: a backup of %s (firmware %s, %s), %s\n", srcHost_.c_str(), srcFw_.c_str(),
                   srcCreated_.empty() ? "undated" : srcCreated_.c_str(), mode_ == Mode::Merge ? "merge" : "replace");
    return true;
  }

  // The backup's library has arrived (in LIB_RESTORE): check it, then plan where its files go.
  bool library() {
    backupLib_.reset(new library::Library(libstore::psram()));
    const library::ReplayReport r = replayFile(*backupLib_, LIB_RESTORE);
    if (!r.ok) return refuse(409, "bad_backup", r.error);
    if (r.skipped) warnings_.push_back(std::to_string(r.skipped) + " damaged line(s) in the backup's library were left out.");
    // Which of the backup's files are images and which are labels.
    for (bool t : {false, true}) {
      for (const library::Disk *d : backupLib_->disks(t)) {
        const string f = libstore::fileOf(*d);
        if (!f.empty()) imagePaths_.insert(f);
      }
      for (const library::Collection *c : backupLib_->collections(t))
        if (!c->label.empty()) {
          labelPaths_.insert(S(c->label));
          labelPaths_.insert(storepath::labelSibling(S(c->label), "thumb"));
        }
    }
    if (!(parts_ & LIBRARY)) {
      unlink(media::fullPath(LIB_RESTORE).c_str());
      return true;
    }
    haveLibrary_ = true;
    if (mode_ == Mode::Replace) {
      nDisks_ = (int)backupLib_->diskCount() + (int)backupLib_->diskCount(true);
      nColls_ = (int)backupLib_->collectionCount() + (int)backupLib_->collectionCount(true);
      nTags_ = (int)backupLib_->tagCount();
      // A file that's here already, the same (path, size and CRC32), needn't be written again.
      libstore::read([&](const library::Library &here) {
        for (const library::Disk *d : backupLib_->disks()) {
          if (d->system || d->crc32.empty()) continue;
          const library::Disk *h = here.diskByPath(d->path);
          if (h && h->crc32 == d->crc32 && h->bytes == d->bytes && !libstore::missing(*h)) files_[S(d->path)] = "";
        }
      });
      return true;
    }
    // Merge: this drive's library plus the backup's, written whole to LIB_RESTORE.
    string text;
    libstore::snapshot(&text);
    library::Library merged(libstore::psram());
    AcceptSink accept;
    merged.replay(textReader(text));
    merged.setSink(&accept);
    text.clear();
    text.shrink_to_fit();
    library::MergeReport mr;
    const library::Result res = merged.merge(
        *backupLib_, &mr, [](const string &p) { return storage::exists(p); },
        [](const library::Disk &d) { return libstore::fileOf(d); });
    if (!res.ok()) return refuse(500, "merge", res.message);
    nDisks_ = mr.disks;
    nColls_ = mr.collections;
    nTags_ = mr.tags;
    sameDisks_ = mr.sameDisks;
    sameColls_ = mr.sameCollections;
    remapped_ = mr.remapped;
    renamed_ = mr.renamed;
    for (const string &s : mr.skipped) skip("", s);
    files_ = mr.files;
    FILE *f = fopen(media::fullPath(LIB_RESTORE).c_str(), "wb");
    bool ok = f != nullptr;
    if (f) {
      merged.compact([&](const string &line) {
        if (ok) ok = fwrite(line.data(), 1, line.size(), f) == line.size() && fputc('\n', f) != EOF;
      });
      ok = fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
      ok = fclose(f) == 0 && ok;
    }
    if (!ok) return refuse(507, "storage", "The merged library couldn't be written: is the drive's memory full?");
    return true;
  }

  bool startFile(const string &path) {
    const Volume v = storepath::volumeOf(path);
    if (v == Volume::Internal && (path == "/db" || under(path, "/db"))) {
      skip(path, "the library's own folder");
      return true;
    }
    uint32_t part;
    bool isLabel = false;
    if (imagePaths_.count(path)) {
      part = v == Volume::Sd ? IMAGES_SD : IMAGES_INTERNAL;
    } else if (labelPaths_.count(path) || under(path, storage::labelsDir(v))) {
      part = LABELS;
      isLabel = storepath::labelCandidateName(storepath::fileName(path));
    } else {
      part = v == Volume::Sd ? IMAGES_SD : IMAGES_INTERNAL;
    }
    if (!(parts_ & part)) return true;  // not chosen
    if (v == Volume::Sd && !sdcard::mounted()) {
      skip(path, sdcard::notIn());
      return true;
    }
    string dest = path;
    auto it = files_.find(path);
    if (it != files_.end()) {
      if (it->second.empty()) {
        if (part != LABELS) same_++;
        return true;  // the same file is here
      }
      dest = it->second;
    } else if (mode_ == Mode::Merge && storage::exists(path)) {
      // A file the backup's library doesn't know about, where a file is already: keep both.
      dest = storepath::uniquePath(storepath::withSuffix(path, " (restored)"),
                                   [](const string &p) { return storage::exists(p); });
      if (dest.empty()) {
        skip(path, "no free file name");
        return true;
      }
    }
    for (const auto &s : staged_)
      if (s.second == dest) {
        skip(path, "it's in the backup twice");
        return true;
      }
    if (storepath::volumeOf(dest) == Volume::Sd) {
      busy_.reset(new sdcard::Busy);
      if (!*busy_) {
        busy_.reset();
        skip(path, sdcard::notIn());
        return true;
      }
    }
    storage::makeDirs(string(storepath::dirName(dest)));
    const string tmp = dest + ".restore";
    f_ = fopen(media::fullPath(tmp).c_str(), "wb");
    if (!f_) {
      busy_.reset();
      return refuse(500, "storage", "The file " + dest + " couldn't be created.");
    }
    staged_.emplace_back(tmp, dest);
    cur_ = dest;
    curPart_ = part;
    curIsLabel_ = isLabel;
    tgt_ = Target::File;
    return true;
  }

  Mode mode_;
  uint32_t parts_;
  Target tgt_ = Target::Skip;
  string mem_, cur_;
  uint32_t curPart_ = 0;
  bool curIsLabel_ = false;
  FILE *f_ = nullptr;
  std::unique_ptr<sdcard::Busy> busy_;
  bool sawManifest_ = false, ended_ = false, frozen_ = false;
  string srcFw_, srcHost_, srcCreated_;
  bool srcSecrets_ = false;
  string settings_;
  bool haveSettings_ = false, haveLibrary_ = false;
  std::unique_ptr<library::Library> backupLib_;
  std::set<string> imagePaths_, labelPaths_;
  std::map<string, string> files_;
  std::vector<std::pair<string, string>> staged_;  // (the .restore file, its place)
  std::vector<std::pair<string, string>> skipped_;
  size_t nSkipped_ = 0;
  std::vector<string> warnings_, remapped_, renamed_;
  int nDisks_ = 0, nColls_ = 0, nTags_ = 0, sameDisks_ = 0, sameColls_ = 0, labels_ = 0, images_ = 0, same_ = 0;
  int nSettings_ = 0;
};

string Restorer::report(bool ok, const string &message) const {
  JsonDoc d;
  d["ok"] = ok;
  d["message"] = message;
  d["mode"] = mode_ == Mode::Merge ? "merge" : "replace";
  d["parts"] = partsCsv(parts_);
  if (net::timeValid()) d["finished"] = isoOf((int64_t)time(nullptr));
  JsonObject src = d["source"].to<JsonObject>();
  src["host"] = srcHost_;
  src["fw"] = srcFw_;
  src["created"] = srcCreated_;
  JsonObject a = d["applied"].to<JsonObject>();
  a["settings"] = nSettings_;
  a["disks"] = nDisks_;
  a["collections"] = nColls_;
  a["tags"] = nTags_;
  a["labels"] = labels_;
  a["images"] = images_;
  JsonObject same = d["alreadyHere"].to<JsonObject>();
  same["disks"] = sameDisks_;
  same["collections"] = sameColls_;
  same["images"] = same_;
  JsonArray sk = d["skipped"].to<JsonArray>();
  for (const auto &s : skipped_) {
    JsonObject o = sk.add<JsonObject>();
    o["path"] = s.first;
    o["reason"] = s.second;
  }
  if (nSkipped_ > skipped_.size()) d["skippedMore"] = nSkipped_ - skipped_.size();
  JsonArray w = d["warnings"].to<JsonArray>();
  for (const string &s : warnings_) w.add(s);
  JsonArray r = d["remapped"].to<JsonArray>();
  for (const string &s : remapped_) r.add(s);
  JsonArray n = d["renamed"].to<JsonArray>();
  for (const string &s : renamed_) n.add(s);
  string out;
  serializeJson(d, out);
  return out;
}

Result Restorer::apply() {
  Result res;
  // 1. The disk out, its changes saved.
  media::remove();
  if (!media::flushNow(30000)) warnings_.push_back("Some of the Amiga's last changes to a disk couldn't be saved.");
  // 2. Files into place. FAT won't rename over a file: the old one goes first.
  int failed = 0;
  for (const auto &s : staged_) {
    const bool sd = storepath::volumeOf(s.second) == Volume::Sd;
    std::unique_ptr<sdcard::Busy> b;
    if (sd) {
      b.reset(new sdcard::Busy);
      if (!*b) {
        failed++;
        continue;
      }
    }
    const string from = media::fullPath(s.first), to = media::fullPath(s.second);
    if (sd) unlink(to.c_str());
    if (rename(from.c_str(), to.c_str()) != 0) {
      failed++;
      unlink(from.c_str());
      skip(s.second, "it couldn't be put in place");
    }
    if (sd) sdcard::noteWritten();
  }
  staged_.clear();
  if (failed) warnings_.push_back(std::to_string(failed) + " file(s) couldn't be put in place.");
  // 3. The library.
  if (haveLibrary_ &&
      rename(media::fullPath(LIB_RESTORE).c_str(), media::fullPath(libstore::journalPath()).c_str()) != 0) {
    warnings_.push_back("The library couldn't be put in place: the drive keeps its own.");
    nDisks_ = nColls_ = nTags_ = 0;
  }
  // 4. Settings. Without the backup's passwords, this drive keeps its Wi-Fi as it is (a network
  // name without its password would cut the drive off).
  if (haveSettings_ && (parts_ & SETTINGS)) {
    JsonDoc in;
    if (deserializeJson(in, settings_) || !in.is<JsonObject>()) {
      warnings_.push_back("The backup's settings couldn't be read.");
    } else {
      settings::Registry &reg = settings::registry();
      const bool secrets = srcSecrets_ && (parts_ & SECRETS);
      JsonObject o = in.as<JsonObject>();
      std::vector<string> drop;
      for (JsonPair kv : o) {
        const string k = kv.key().c_str();
        const settings::Def *def = reg.def(k);
        if (!secrets && (k.compare(0, 5, "wifi.") == 0 || (def && def->type == settings::Type::Secret))) drop.push_back(k);
      }
      for (const string &k : drop) o.remove(k);
      if (!secrets && !drop.empty()) warnings_.push_back("The drive kept its own Wi-Fi settings: the backup has no passwords.");
      if (mode_ == Mode::Replace)
        for (const settings::Def &def : reg.defs()) {
          if (def.session || !o[def.key].isNull()) continue;  // in the backup: set below
          if (!secrets && (def.group == "wifi" || def.type == settings::Type::Secret)) continue;
          reg.reset(def.key);  // newer than the backup, or left at its default there
        }
      string text;
      serializeJson(in, text);
      const settings::Report r = reg.fromJson(text, false);
      nSettings_ = (int)r.applied.size();
      for (const string &e : r.errors) warnings_.push_back("Setting " + e);
      if (!r.unknown.empty()) {
        string list;
        for (const string &k : r.unknown) list += (list.empty() ? "" : ", ") + k;
        warnings_.push_back("Settings this firmware doesn't have were left out: " + list + ".");
      }
    }
  }
  res.ok = true;
  res.status = 200;
  char msg[160];
  snprintf(msg, sizeof msg, "Restored %d disks, %d collections, %d labels and %d disk images%s. The drive restarts now.",
           nDisks_, nColls_, labels_, images_, nSettings_ ? ", and the settings" : "");
  res.message = msg;
  res.reportJson = report(true, msg);
  // 5. The report, for the page to show after the restart.
  FILE *f = fopen(media::fullPath(REPORT).c_str(), "wb");
  if (f) {
    fwrite(res.reportJson.data(), 1, res.reportJson.size(), f);
    fclose(f);
  }
  return res;
}

void restartNow(void *) {
  if (!libstore::isFrozen()) libstore::savePending();
  esp_restart();
}

// Deletes a folder and everything in it (the VFS path). False if something stayed.
bool removeTree(const string &vfs) {
  DIR *d = opendir(vfs.c_str());
  if (!d) return unlink(vfs.c_str()) == 0;
  bool ok = true;
  while (struct dirent *e = readdir(d)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    const string p = vfs + "/" + e->d_name;
    struct stat st;
    if (stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) ok = removeTree(p) && ok;
    else ok = unlink(p.c_str()) == 0 && ok;
  }
  closedir(d);
  return rmdir(vfs.c_str()) == 0 && ok;
}

// ------------------------------------------------------------------ console
bool cmdBackup(const console::Args &a, console::Out &out) {
  if (a[1] == "list") {
    std::vector<SdBackup> list;
    string err;
    if (!listSd(&list, &err)) {
      out.printf("%s\n", err.c_str());
      return true;
    }
    if (list.empty()) out.println("No backups on the SD card.");
    for (const SdBackup &b : list) out.printf("  %-48s %10llu bytes\n", b.name.c_str(), (unsigned long long)b.bytes);
    return true;
  }
  if (a[1] == "sd") {
    uint32_t parts;
    string err;
    if (!parseParts(a[2], &parts, &err)) {
      out.printf("%s\n", err.c_str());
      return true;
    }
    if (!startToSd(parts, 0, &err)) out.printf("%s\n", err.c_str());
    else out.printf("Backing up (%s) to the SD card: `log` shows when it's done.\n", partsCsv(parts).c_str());
    return true;
  }
  const Estimate e = estimate();
  out.printf("backup sizes: settings %llu, library %llu, labels %llu (%u files), images internal %llu (%u), "
             "SD %llu (%u)%s\n",
             (unsigned long long)e.settings, (unsigned long long)e.library, (unsigned long long)e.labels,
             (unsigned)e.labelFiles, (unsigned long long)e.imagesInternal, (unsigned)e.imageFilesInternal,
             (unsigned long long)e.imagesSd, (unsigned)e.imageFilesSd, e.sdIn ? "" : " (the SD card isn't in)");
  const Job j = job();
  if (j.id) out.printf("last backup job: %s %s %s\n", j.state.c_str(), j.name.c_str(), j.message.c_str());
  return true;
}

// `restore <name> [merge|replace] [parts]`: from the SD card, in a task of its own (it can take
// minutes); the result goes to the log, and the drive restarts when it worked.
struct FromSd {
  string name;
  Mode mode;
  uint32_t parts;
};

void restoreTask(void *arg) {
  std::unique_ptr<FromSd> a((FromSd *)arg);
  Result r;
  {
    sdcard::Busy busy;
    FILE *f = busy ? fopen(media::fullPath(sdPath(a->name)).c_str(), "rb") : nullptr;
    if (!f) {
      r.message = busy ? "There's no backup called " + a->name + " on the SD card." : sdcard::notIn();
    } else {
      struct stat st;
      fstat(fileno(f), &st);
      r = restore(a->mode, a->parts, (uint64_t)st.st_size, [&](uint8_t *buf, size_t len) -> int {
        const size_t k = fread(buf, 1, len, f);
        return k ? (int)k : (ferror(f) ? -1 : 0);
      });
      fclose(f);
    }
  }
  if (r.ok) {
    CONSOLE.printf("restore: %s\n", r.message.c_str());
    restartSoon(1000);
  } else {
    CONSOLE.printf("  ! restore: %s\n", r.message.c_str());
  }
  release();
  vTaskDeleteWithCaps(nullptr);
}

bool cmdRestore(const console::Args &a, console::Out &out) {
  if (a.size() < 2) return false;
  Mode mode = Mode::Merge;
  if (a.size() > 2) {
    if (a[2] == "replace") mode = Mode::Replace;
    else if (a[2] != "merge") return false;
  }
  uint32_t parts = ALL;
  string err = checkName(a[1]);
  if (err.empty()) parseParts(a[3], &parts, &err, ALL);
  if (!err.empty()) {
    out.printf("%s\n", err.c_str());
    return true;
  }
  if (!media::orphans().empty()) {
    out.println("Changes to a disk are waiting for its SD card: put it back, or save or discard them first.");
    return true;
  }
  if (!claim("a restore", &err)) {
    out.printf("%s\n", err.c_str());
    return true;
  }
  media::flushNow(30000);
  FromSd *x = new FromSd{a[1], mode, parts};
  if (xTaskCreatePinnedToCoreWithCaps(restoreTask, "restore", 8192, x, 2, nullptr, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
    delete x;
    release();
    out.println("The drive is short of memory. Try again in a moment.");
    return true;
  }
  out.printf("Restoring %s (%s) from the SD card: `log` shows how it went; the drive restarts when it's done.\n",
             a[1].c_str(), mode == Mode::Merge ? "merge" : "replace");
  return true;
}

bool cmdFactoryReset(const console::Args &a, console::Out &out) {
  Scope s;
  if (!parseScope(a[1], &s)) return false;
  const bool sd = a[2] == "sd";
  const string err = factoryReset(s, sd);
  if (!err.empty()) {
    out.printf("%s\n", err.c_str());
    return true;
  }
  out.println("Factory reset done. The drive restarts now.");
  restartSoon(500);
  return true;
}

}  // namespace

// ------------------------------------------------------------------ public
bool parseParts(const string &csv, uint32_t *parts, string *err, uint32_t dflt) {
  static const struct {
    const char *name;
    uint32_t bit;
  } NAMES[] = {{"settings", SETTINGS}, {"secrets", SECRETS}, {"library", LIBRARY}, {"labels", LABELS},
               {"images-internal", IMAGES_INTERNAL}, {"images-sd", IMAGES_SD}, {"all", ALL}};
  if (csv.empty()) {
    *parts = dflt;
    return true;
  }
  uint32_t p = 0;
  size_t a = 0;
  while (a <= csv.size()) {
    size_t b = csv.find(',', a);
    if (b == string::npos) b = csv.size();
    const string w = trimmed(csv.substr(a, b - a));
    bool found = w.empty();
    for (const auto &n : NAMES)
      if (w == n.name) {
        p |= n.bit;
        found = true;
      }
    if (!found) {
      *err = "Unknown part '" + w + "': use settings, secrets, library, labels, images-internal, images-sd.";
      return false;
    }
    a = b + 1;
  }
  if (!p) {
    *err = "Choose at least one part to back up.";
    return false;
  }
  if ((p & SECRETS) && !(p & SETTINGS)) p |= SETTINGS;  // the secrets live in the settings
  *parts = p;
  return true;
}

string partsCsv(uint32_t parts) {
  string s;
  auto add = [&](uint32_t bit, const char *n) {
    if (parts & bit) s += (s.empty() ? "" : ",") + string(n);
  };
  add(SETTINGS, "settings");
  add(SECRETS, "secrets");
  add(LIBRARY, "library");
  add(LABELS, "labels");
  add(IMAGES_INTERNAL, "images-internal");
  add(IMAGES_SD, "images-sd");
  return s;
}

bool claim(const char *jobName, string *what) {
  std::lock_guard<std::mutex> l(claimMtx);
  if (claimed) {
    if (what) *what = string("The drive is busy with ") + claimed + ". Try again when it's finished.";
    return false;
  }
  claimed = jobName;
  return true;
}

void release() {
  std::lock_guard<std::mutex> l(claimMtx);
  claimed = nullptr;
}

uint64_t Estimate::total(uint32_t parts) const {
  uint64_t t = 0;
  if (parts & SETTINGS) t += settings;
  if (parts & LIBRARY) t += library;
  if (parts & LABELS) t += labels;
  if (parts & IMAGES_INTERNAL) t += imagesInternal;
  if (parts & IMAGES_SD) t += imagesSd;
  return t;
}

Estimate estimate() {
  Estimate e;
  e.sdIn = sdcard::mounted();
  e.settings = settings::registry().valuesJson(false).size();
  string lib;
  e.library = libstore::snapshot(&lib);
  for (const Item &it : collect(ALL, nullptr)) {
    if (it.part == LABELS) {
      e.labels += it.bytes;
      e.labelFiles += it.label;
    } else if (it.part == IMAGES_SD) {
      e.imagesSd += it.bytes;
      e.imageFilesSd++;
    } else {
      e.imagesInternal += it.bytes;
      e.imageFilesInternal++;
    }
  }
  return e;
}

string fileName(int64_t nowEpoch) {
  string host = settings::registry().get("wifi.host");
  if (host.empty()) host = "drive";
  const int64_t t = nowOr(nowEpoch);
  if (!t) return "ard-backup-" + host + ".tar";
  const time_t tt = (time_t)t;
  struct tm g;
  gmtime_r(&tt, &g);
  char b[24];
  strftime(b, sizeof b, "%Y%m%d-%H%M", &g);
  return "ard-backup-" + host + "-" + b + ".tar";
}

string write(uint32_t parts, int64_t nowEpoch, const Sink &sink, const Progress &progress) {
  const int64_t now = nowOr(nowEpoch);
  std::vector<string> missing;
  const std::vector<Item> items = collect(parts, &missing);
  const string settingsText = (parts & SETTINGS) ? settings::registry().valuesJson(parts & SECRETS) : "";
  string libText;
  if (parts & LIBRARY) libstore::snapshot(&libText);

  // The manifest.
  JsonDoc m;
  m["format"] = FORMAT;
  m["fw"] = esp_app_get_description()->version;
  const string created = isoOf(now);
  if (created.empty()) m["created"] = nullptr;
  else m["created"] = created;
  m["host"] = settings::registry().get("wifi.host");
  m["serial"] = gwdev::usbSerial();
  JsonArray pa = m["parts"].to<JsonArray>();
  for (uint32_t bit = 1; bit <= IMAGES_SD; bit <<= 1)
    if (parts & bit) pa.add(partsCsv(bit));
  const libstore::Stats st = libstore::stats();
  JsonObject c = m["counts"].to<JsonObject>();
  c["disks"] = st.disks;
  c["collections"] = st.collections;
  c["tags"] = st.tags;
  c["trashDisks"] = st.trashDisks;
  c["trashCollections"] = st.trashCollections;
  uint64_t labelsInt = 0, labelsSd = 0, imagesInt = 0, imagesSd = 0;
  uint32_t nLabels = 0, nImages = 0;
  for (const Item &it : items) {
    const bool sd = storepath::volumeOf(it.path) == Volume::Sd;
    if (it.part == LABELS) {
      (sd ? labelsSd : labelsInt) += it.bytes;
      nLabels += it.label;
    } else {
      (sd ? imagesSd : imagesInt) += it.bytes;
      nImages++;
    }
  }
  c["labels"] = nLabels;
  c["images"] = nImages;
  JsonObject b = m["bytes"].to<JsonObject>();
  b["settings"] = settingsText.size();
  b["library"] = libText.size();
  b["labelsInternal"] = labelsInt;
  b["labelsSd"] = labelsSd;
  b["imagesInternal"] = imagesInt;
  b["imagesSd"] = imagesSd;
  const catalogue::Info ci = catalogue::info();
  if (ci.present) {
    JsonObject cat = m["catalogue"].to<JsonObject>();
    cat["buildDate"] = ci.buildDate;
    cat["records"] = ci.records;
  } else {
    m["catalogue"] = nullptr;
  }
  JsonArray mi = m["missing"].to<JsonArray>();
  for (const string &p : missing) mi.add(p);
  string manifest;
  serializeJsonPretty(m, manifest);

  const uint64_t total = manifest.size() + settingsText.size() + libText.size() + labelsInt + labelsSd + imagesInt + imagesSd;
  uint64_t done = 0;
  uint32_t lastReport = 0;
  auto advance = [&](size_t n) {
    done += n;
    if (progress && millis() - lastReport >= 100) {
      lastReport = millis();
      progress(done, total);
    }
  };

  PsramBuf out(CHUNK), buf(CHUNK);
  if (!out.p || !buf.p) return "The drive is short of memory. Try again in a moment.";
  bool sinkFailed = false;
  Buffered bufd(sink, out.p);
  tar::Writer w([&](const uint8_t *p, size_t n) {
    if (!bufd.put(p, n)) sinkFailed = true;
    return !sinkFailed;
  });
  const string failMsg = "The backup couldn't be sent or saved.";
  if (!w.add("manifest.json", manifest.data(), manifest.size(), now)) return failMsg;
  advance(manifest.size());
  if ((parts & SETTINGS) && !w.add("settings.json", settingsText.data(), settingsText.size(), now)) return failMsg;
  advance(settingsText.size());
  if (parts & LIBRARY) {
    if (!w.add("library.jsonl", libText.data(), libText.size(), now)) return failMsg;
    advance(libText.size());
    libText.clear();
    libText.shrink_to_fit();
  }
  for (const Item &it : items) {
    if (!w.file(tarNameOf(it.path), it.bytes, now)) return failMsg;
    const string err = streamFile(it, w, buf.p, advance);
    if (!err.empty()) return err;
    if (sinkFailed || !w.end()) return failMsg;
  }
  if (!w.finish() || !bufd.flush()) return failMsg;
  if (progress) progress(total, total);
  CONSOLE.printf("backup: %s, %u labels, %u images, %llu bytes\n", partsCsv(parts).c_str(), (unsigned)nLabels,
                 (unsigned)nImages, (unsigned long long)w.bytes());
  return "";
}

string checkName(const string &name) {
  if (name.empty() || name.size() > 120) return "Give the backup's file name.";
  if (name[0] == '.' || name.find_first_of("/\\:") != string::npos) return "That isn't a backup's file name.";
  for (unsigned char ch : name)
    if (ch < 0x20 || ch == 0x7F) return "That isn't a backup's file name.";
  if (name.size() < 5 || strcasecmp(name.c_str() + name.size() - 4, ".tar") != 0) return "A backup's file name ends in .tar.";
  return "";
}

string sdPath(const string &name) { return sdcard::folder("backups") + "/" + name; }

uint32_t startToSd(uint32_t parts, int64_t nowEpoch, string *err) {
  if (!sdcard::mounted()) {
    *err = sdcard::notIn();
    return 0;
  }
  if (!claim("a backup to the SD card", err)) return 0;
  const Estimate e = estimate();
  const uint64_t need = e.total(parts) + (uint64_t)(e.labelFiles + e.imageFilesInternal + e.imageFilesSd) * 1536;
  if (need + SPARE > sdcard::info().freeB) {
    char t[160];
    snprintf(t, sizeof t, "There isn't room on the SD card: this backup needs about %.1f MB.", need / 1048576.0);
    *err = t;
    release();
    return 0;
  }
  if (!media::flushNow(30000)) {
    *err = "The drive is still saving the Amiga's changes; try again in a few seconds.";
    release();
    return 0;
  }
  storage::makeDirs(sdcard::folder("backups"));
  ToSd *a = new ToSd{parts, nowEpoch, fileName(nowEpoch)};
  const uint32_t id = nextJob++;
  cancelWanted = false;
  setJob([&](Job &j) {
    j = Job();
    j.id = id;
    j.kind = "backup";
    j.state = "running";
    j.name = a->name;
    j.total = e.total(parts);
    j.message = "Saving " + a->name + " on the SD card…";
  });
  if (xTaskCreatePinnedToCoreWithCaps(toSdTask, "backup", 8192, a, 2, nullptr, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
    delete a;
    *err = "The drive is short of memory. Try again in a moment.";
    setJob([&](Job &j) {
      j.state = "failed";
      j.message = *err;
    });
    release();
    return 0;
  }
  return id;
}

void cancelJob() {
  if (job().state == "running") cancelWanted = true;
}

Job job() {
  std::lock_guard<std::mutex> l(jobMtx);
  return job_;
}

bool listSd(std::vector<SdBackup> *out, string *err) {
  out->clear();
  sdcard::Busy busy;
  if (!busy) {
    *err = sdcard::notIn();
    return false;
  }
  const string dir = media::fullPath(sdcard::folder("backups"));
  DIR *d = opendir(dir.c_str());
  if (!d) return true;  // no backups yet
  std::vector<std::pair<time_t, SdBackup>> found;
  while (struct dirent *e = readdir(d)) {
    const string n = e->d_name;
    if (!checkName(n).empty()) continue;
    struct stat st;
    if (stat((dir + "/" + n).c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
    SdBackup b;
    b.name = n;
    b.bytes = (uint64_t)st.st_size;
    // The manifest: the first entry.
    struct First : tar::Handler {
      string name, data;
      bool done = false;
      bool onEntry(const tar::Entry &en) override {
        if (!name.empty()) {
          done = true;
          return false;
        }
        name = en.name;
        return en.name == "manifest.json" && en.size <= MANIFEST_MAX;
      }
      bool onData(const uint8_t *p, size_t k) override {
        data.append((const char *)p, k);
        return true;
      }
      bool onEntryEnd() override {
        done = true;
        return false;  // that's all we need
      }
    } first;
    tar::Reader rd(first);
    if (FILE *f = fopen((dir + "/" + n).c_str(), "rb")) {
      uint8_t buf[1024];
      size_t k;
      while (!first.done && !rd.failed() && (k = fread(buf, 1, sizeof buf, f)) > 0) rd.feed(buf, k);
      fclose(f);
    }
    if (first.done && first.name == "manifest.json") b.manifest = first.data;
    found.emplace_back(st.st_mtime, b);
  }
  closedir(d);
  std::sort(found.begin(), found.end(), [](const std::pair<time_t, SdBackup> &a, const std::pair<time_t, SdBackup> &b) {
    return a.first != b.first ? a.first > b.first : a.second.name > b.second.name;
  });
  for (auto &f : found) out->push_back(std::move(f.second));
  return true;
}

bool removeSd(const string &name, string *err) {
  *err = checkName(name);
  if (!err->empty()) return false;
  sdcard::Busy busy;
  if (!busy) {
    *err = sdcard::notIn();
    return false;
  }
  if (unlink(media::fullPath(sdPath(name)).c_str()) != 0) {
    *err = "There's no backup called " + name + " on the SD card.";
    return false;
  }
  sdcard::noteWritten();
  CONSOLE.printf("backup: deleted %s from the SD card\n", name.c_str());
  return true;
}

Result restore(Mode mode, uint32_t parts, uint64_t length, const Source &src, const Progress &progress) {
  Result res;
  PsramBuf buf(CHUNK);
  if (!buf.p) {
    res.status = 503;
    res.code = "busy";
    res.message = "The drive is short of memory. Try again in a moment.";
    return res;
  }
  std::unique_ptr<Restorer> r(new Restorer(mode, parts));
  tar::Reader rd(*r);
  r->rd = &rd;
  uint64_t got = 0;
  uint32_t last = 0;
  const uint32_t t0 = millis();
  bool cut = false;
  for (;;) {
    const int k = src(buf.p, CHUNK);
    if (k < 0) {
      cut = true;
      break;
    }
    if (k == 0) break;
    got += (uint64_t)k;
    if (!rd.feed(buf.p, (size_t)k)) break;
    if (progress && millis() - last >= 250) {
      last = millis();
      progress(got, length);
    }
  }
  if (cut) rd.fail("The backup stopped arriving before all of it was there, so nothing was restored.");
  else rd.finish();
  if (rd.failed()) {
    const string why = rd.error();
    r->cleanup();
    CONSOLE.printf("  ! restore refused: %s\n", why.c_str());
    res.status = cut ? 400 : r->status;
    res.code = cut ? "incomplete" : r->code;
    res.message = why;
    res.reportJson = r->report(false, why);
    return res;
  }
  res = r->apply();
  CONSOLE.printf("restore: done in %lu ms (%llu bytes): %s\n", (unsigned long)(millis() - t0), (unsigned long long)got,
                 res.message.c_str());
  return res;
}

string takeReport() {
  const string p = media::fullPath(REPORT);
  FILE *f = fopen(p.c_str(), "rb");
  if (!f) return "";
  string s;
  char b[512];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0 && s.size() < 256 * 1024) s.append(b, n);
  fclose(f);
  unlink(p.c_str());
  return s;
}

bool parseScope(const string &s, Scope *out) {
  if (s == "settings") *out = Scope::Settings;
  else if (s == "library") *out = Scope::Library;
  else if (s == "everything") *out = Scope::Everything;
  else return false;
  return true;
}

string factoryReset(Scope s, bool eraseSd) {
  Claim c("a factory reset");
  if (!c.ok) return c.busyWith;
  if (!media::orphans().empty())
    return "Changes to a disk are waiting for its SD card, and a reset would lose them. Put the card back, or save or "
           "discard them on the Storage page first.";
  libstore::freeze("The drive is being reset.");
  media::remove();
  media::flushNow(30000);
  const char *what = s == Scope::Settings ? "settings" : s == Scope::Library ? "library" : "everything";
  CONSOLE.printf("factory reset: %s%s\n", what, eraseSd ? " and the SD card's folder" : "");
  // Settings: the whole NVS namespace.
  nvs_handle_t h;
  if (nvs_open("ard", NVS_READWRITE, &h) == ESP_OK) {
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
  }
  if (s == Scope::Library) {
    const string db = media::fullPath("/db");
    if (DIR *d = opendir(db.c_str())) {
      while (struct dirent *e = readdir(d))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) unlink((db + "/" + e->d_name).c_str());
      closedir(d);
    }
  }
  if (s == Scope::Everything) {
    const esp_err_t e = esp_littlefs_format("spiffs");
    if (e != ESP_OK) CONSOLE.printf("  ! factory reset: formatting the drive's memory failed (%s)\n", esp_err_to_name(e));
  }
  if (s == Scope::Everything && eraseSd) {
    sdcard::Busy busy;
    if (busy) {
      const string root = media::fullPath("sd:" + sdcard::root());
      if (!removeTree(root)) CONSOLE.println("  ! factory reset: not everything on the SD card could be deleted");
      sdcard::noteWritten();
    } else {
      CONSOLE.println("  factory reset: the SD card isn't in; nothing on it was deleted");
    }
  }
  return "";
}

void restartSoon(uint32_t ms) {
  esp_timer_create_args_t a = {};
  a.callback = restartNow;
  a.name = "restart";
  esp_timer_handle_t t;
  if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, (uint64_t)ms * 1000);
}

void begin() {
  console::add({"backup", "[sd [parts]|list]", "backup sizes; back up to the SD card; list the backups there",
                "Back up the drive to the SD card: settings, the library and labels unless you name the parts.",
                "system", console::SLOW, cmdBackup});
  console::add({"restore", "<name.tar> [merge|replace] [parts]",
                "restore a backup from the SD card (default: merge, every part); restarts",
                "Put a backup saved on the SD card back onto the drive. The drive restarts afterwards.", "system",
                console::DANGER | console::SLOW, cmdRestore});
  console::add({"factory-reset", "<settings|library|everything> [sd]",
                "erase settings / + library / + the drive's memory (sd: also <sd.root>); restarts",
                "Erase the drive back to how it came. It restarts afterwards. This can't be undone.", "system",
                console::DANGER | console::SLOW, cmdFactoryReset});
}

}  // namespace backup
