// library_store.cpp - see library_store.h.
//
// The journal (/db/library.jsonl on LittleFS) gets one line per change: open for append, write,
// fflush, fsync, close. Appending is cheap on LittleFS (unlike a mid-file write). Compaction
// writes the records to /db/library.jsonl.new and renames it over the journal (atomic on
// LittleFS); lines appended while it writes go to both files. A power cut can tear at most the
// last line, which replay skips; the journal is then rewritten at boot so the next append
// doesn't land on the torn line.
#include "library_store.h"

#include <dirent.h>
#include <esp_heap_caps.h>
#include <nvs.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <set>

#include "AdfDir.h"
#include "AdfFormat.h"
#include "AmigaMfm.h"
#include "DiskName.h"
#include "StoragePaths.h"
#include "app.h"
#include "catalogue.h"
#include "console.h"
#include "label_store.h"
#include "media.h"
#include "net.h"
#include "sdcard.h"
#include "settings_nvs.h"
#include "storage.h"

namespace libstore {

namespace {

using library::Collection;
using library::Disk;
using library::Err;
using library::Kind;
using library::Library;
using library::Result;
using std::string;

const char *const JOURNAL = "/db/library.jsonl";
const char *const JOURNAL_NEW = "/db/library.jsonl.new";
const char *const LAST_KEY = "drive.lastColl";  // NVS (namespace "ard"), written only when it changes

// Strings and containers of the library live in PSRAM: thousands of small strings would
// otherwise all be internal RAM (allocations under 4 KB stay internal by default).
class PsramResource : public std::pmr::memory_resource {
  void *do_allocate(size_t n, size_t align) override {
    void *p = heap_caps_aligned_alloc(align < 4 ? 4 : align, n ? n : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_aligned_alloc(align < 4 ? 4 : align, n ? n : 1, MALLOC_CAP_8BIT);
    if (!p) abort();  // no exceptions in the firmware: out of memory is fatal, as for new
    return p;
  }
  void do_deallocate(void *p, size_t, size_t) override { heap_caps_free(p); }
  bool do_is_equal(const memory_resource &o) const noexcept override { return this == &o; }
};

SemaphoreHandle_t mtx;
struct Lock {
  Lock() { xSemaphoreTakeRecursive(mtx, portMAX_DELAY); }
  ~Lock() { xSemaphoreGiveRecursive(mtx); }
};

// Held by the background checks while they have an image file open: esp_littlefs refuses to
// rename or delete an open file. The Trashcan says it wants it (fileWanted), so a check gives way.
SemaphoreHandle_t fileMtx;
std::atomic<int> fileWanted{0};
struct FileLock {
  FileLock() {
    fileWanted++;
    xSemaphoreTake(fileMtx, portMAX_DELAY);
    fileWanted--;
  }
  ~FileLock() { xSemaphoreGive(fileMtx); }
};

Library *lib;
bool fsOk = false;
std::atomic<uint32_t> rev_{1};
std::atomic<uint32_t> nDisks{0}, nColls{0}, nTrashDisks{0}, nTrashColls{0};
std::set<string> missing_;  // disk ids whose file isn't there
std::set<string> stale_;    // disk ids whose file changed since their checks
std::set<string> failed_;   // disk ids whose checks couldn't be made (not retried until reload)
std::map<string, string> catLooked_;  // disk id -> the CRC32 last looked up in the catalogue (this boot)
std::set<string> placeFailed_;    // disk ids whose file couldn't be moved where it belongs (until the next change)
std::set<string> unshareFailed_;  // "<collection>/<disk>" copies that couldn't be made (until the next change)
std::atomic<bool> scanWanted{false};  // scan the images dirs for new files in the storage task's spare time

// The storage task's spare-time jobs, defined further down.
bool saveTouch();
bool importStep();
bool placeOne();
bool unshareOne();
bool copyDisk(const string &id, string *newId, string *err);
void removeEmptyDirs(string dir, const string &stop);
size_t journalLines = 0, skippedLines = 0;
uint32_t compactions = 0;
string lastCompaction;
string problem;  // why changes aren't saved

string isoNow() {
  if (!net::timeValid()) return "";
  const time_t t = time(nullptr);
  struct tm g;
  gmtime_r(&t, &g);
  char b[24];
  strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g);
  return b;
}

string S(const library::Str &s) { return string(s.data(), s.size()); }

// ------------------------------------------------------------------ files
// A file on a volume: the drive's own storage ("/...") or the SD card ("sd:/...").
bool isFile(const string &path) { return storepath::isFile(path); }
bool onSd(const string &path) { return storepath::volumeOf(path) == storepath::Volume::Sd; }

// SD paths take sdcard::Busy; with the card out they don't exist (no card access).
bool exists(const string &path) { return storage::exists(path); }
long sizeOf(const string &path) { return storage::fileSize(path); }

bool fileMissing(const string &path) {
  if (diskset::isProgramImage(path)) return media::programSize(path) < 0;
  return !exists(path);
}

void mkdirs(const string &dir) { storage::makeDirs(dir); }

// Renames or deletes a file on its volume (SD: under sdcard::Busy). False if it couldn't.
bool renameFile(const string &from, const string &to) {
  std::unique_ptr<sdcard::Busy> b;
  if (onSd(from)) {
    b.reset(new sdcard::Busy);
    if (!*b) return false;
  }
  return rename(media::fullPath(from).c_str(), media::fullPath(to).c_str()) == 0;
}
bool deleteFile(const string &path) {
  std::unique_ptr<sdcard::Busy> b;
  if (onSd(path)) {
    b.reset(new sdcard::Busy);
    if (!*b) return false;
    sdcard::noteWritten();
  }
  return unlink(media::fullPath(path).c_str()) == 0;
}

// Where a trashed disk's file goes: <volume>/trash/<id>-<file>: /trash/... internally,
// sd:<sd.root>/trash/... on the SD card.
string trashDirOf(const string &path) { return onSd(path) ? sdcard::folder("trash") : "/trash"; }
string trashPathOf(const Disk &d) {
  const string p = S(d.path);
  return trashDirOf(p) + "/" + S(d.id) + "-" + string(storepath::fileName(p));
}

// "/images/x.adf" -> "/images/x (restored).adf" (then " (restored 2)", ...).
string restoredName(const string &path, int n) {
  const size_t slash = path.rfind('/');
  const size_t dot = path.rfind('.');
  const size_t cut = dot != string::npos && (slash == string::npos || dot > slash) ? dot : path.size();
  return path.substr(0, cut) + (n == 1 ? " (restored)" : " (restored " + std::to_string(n) + ")") + path.substr(cut);
}

bool writeWhole(const string &path, const string &text) {
  FILE *f = fopen(media::fullPath(path).c_str(), "wb");
  if (!f) return false;
  bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
  ok = fflush(f) == 0 && ok;
  ok = fsync(fileno(f)) == 0 && ok;
  return fclose(f) == 0 && ok;
}

// The journal file. While a compaction writes the new file, appended lines are also kept, to
// be added to the new file before it replaces the old one.
struct FileSink : library::JournalSink {
  bool compacting = false;
  std::vector<string> pending;
  bool append(const string &line) override {
    FILE *f = fopen(media::fullPath(JOURNAL).c_str(), "ab");
    if (!f) return false;
    bool ok = fwrite(line.data(), 1, line.size(), f) == line.size() && fputc('\n', f) != EOF;
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (ok) {
      journalLines++;
      if (compacting) pending.push_back(line);
    }
    return ok;
  }
};

// RAM only (no storage): accepts every line, saves nothing.
struct NullSink : library::JournalSink {
  bool append(const string &) override { return true; }
};

// Collects lines (the first-boot import, written as one file afterwards).
struct MemorySink : library::JournalSink {
  bool append(const string &) override { return true; }
};

FileSink fileSink;
NullSink nullSink;

// ------------------------------------------------------------------ after a change
void recount() {
  nDisks = lib->diskCount();
  nColls = lib->collectionCount();
  nTrashDisks = lib->diskCount(true);
  nTrashColls = lib->collectionCount(true);
}

// Under the library lock: media gets the new collections (no I/O), clients a new rev.
void changed() {
  recount();
  media::setSets(lib->toSets());
  rev_++;
  placeFailed_.clear();
  unshareFailed_.clear();
}

void checkMissing(const Disk &d) {
  if (fileMissing(S(d.path))) missing_.insert(S(d.id));
  else missing_.erase(S(d.id));
}

void checkAllMissing() {
  missing_.clear();
  for (const Disk *d : lib->disks()) checkMissing(*d);
}

// ------------------------------------------------------------------ journal
// Reads the journal line by line into replay(). *cleanEnd: the file ends with a newline.
library::ReplayReport replayFile(bool *cleanEnd) {
  *cleanEnd = true;
  FILE *f = fopen(media::fullPath(JOURNAL).c_str(), "rb");
  if (!f) {
    library::ReplayReport r;
    r.ok = false;
    r.error = "The library file couldn't be opened.";
    return r;
  }
  char buf[512];
  bool eof = false;
  library::ReplayReport r = lib->replay([&](string &line) {
    line.clear();
    if (eof) return false;
    for (;;) {
      if (!fgets(buf, sizeof buf, f)) {
        eof = true;
        if (!line.empty()) *cleanEnd = false;  // a last line without its newline
        return !line.empty();
      }
      line += buf;
      if (!line.empty() && line.back() == '\n') {
        line.pop_back();  // replay() counts the newline itself
        return true;
      }
    }
  });
  fclose(f);
  return r;
}

// Rewrites the journal from the library. Under the lock only while taking the snapshot and
// while swapping the files.
bool compactNow(string *msg) {
  if (!fsOk || lib->lockedWhy().size() || problem.size()) {
    if (msg) *msg = "The library isn't saved to storage, so there's nothing to compact.";
    return false;
  }
  string text;
  size_t before;
  {
    Lock l;
    before = lib->journalBytes();
    lib->compact([&](const string &line) {
      text += line;
      text += '\n';
    });
    fileSink.compacting = true;
    fileSink.pending.clear();
  }
  const uint32_t t0 = millis();
  bool ok = writeWhole(JOURNAL_NEW, text);
  Lock l;
  size_t bytes = text.size();
  if (ok && !fileSink.pending.empty()) {
    FILE *f = fopen(media::fullPath(JOURNAL_NEW).c_str(), "ab");
    ok = f != nullptr;
    for (const string &line : fileSink.pending) {
      if (!ok) break;
      ok = fwrite(line.data(), 1, line.size(), f) == line.size() && fputc('\n', f) != EOF;
      bytes += line.size() + 1;
    }
    if (f) {
      ok = fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
      ok = fclose(f) == 0 && ok;
    }
  }
  if (ok) ok = rename(media::fullPath(JOURNAL_NEW).c_str(), media::fullPath(JOURNAL).c_str()) == 0;
  fileSink.compacting = false;
  fileSink.pending.clear();
  if (!ok) {
    unlink(media::fullPath(JOURNAL_NEW).c_str());
    if (msg) *msg = "The library couldn't be rewritten; the old file is kept.";
    CONSOLE.println("  ! library: compaction failed; the journal is unchanged");
    return false;
  }
  lib->compacted(bytes);
  compactions++;
  lastCompaction = isoNow();
  char b[120];
  snprintf(b, sizeof b, "library: journal compacted, %u -> %u bytes in %lu ms", (unsigned)before, (unsigned)bytes,
           (unsigned long)(millis() - t0));
  CONSOLE.println(b);
  if (msg) *msg = b + 9;
  return true;
}

// ------------------------------------------------------------------ first boot
string readText(const string &path) {
  string text;
  FILE *f = fopen(media::fullPath(path).c_str(), "rb");
  if (!f) return text;
  char buf[512];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
  fclose(f);
  return text;
}

// The firmware's own disks, as system disks, whether or not a collection uses them.
int addProgramDisks() {
  int n = 0;
  for (const string &p : media::programImages()) {
    if (lib->diskByPath(p)) continue;
    Disk d;
    const size_t c = p.find(':');
    string name = Library::cleanName(p.substr(c + 1, p.rfind('.') > c ? p.rfind('.') - c - 1 : string::npos));
    d.name.assign(name.empty() ? "System disk" : name);
    d.path.assign(p);
    if (lib->putDisk(d).ok()) n++;
  }
  return n;
}

// Image files in /images that no record uses: unassigned disks.
int addLooseImages() {
  int n = 0;
  DIR *dir = opendir(media::fullPath("/images").c_str());
  if (!dir) return 0;
  while (struct dirent *e = readdir(dir)) {
    const string name = e->d_name;
    if (name.size() < 5 || strcasecmp(name.c_str() + name.size() - 4, ".adf") != 0) continue;
    const string path = "/images/" + name;
    if (lib->diskByPath(path)) continue;
    const string err = Library::checkPath(path);
    if (!err.empty()) {
      CONSOLE.printf("  ! library: %s skipped: %s\n", path.c_str(), err.c_str());
      continue;
    }
    Disk d;
    string nm = Library::cleanName(name.substr(0, name.size() - 4));
    d.name.assign(nm.empty() ? "Disk" : nm);
    d.path.assign(path);
    if (lib->putDisk(d).ok()) n++;
  }
  closedir(dir);
  return n;
}

// A fresh drive: the collections from /disks.txt (or the built-in list), every system disk and
// every loose image, written as one new journal.
void firstBoot() {
  string text = readText("/disks.txt");
  const bool fromFile = !text.empty();
  MemorySink mem;
  lib->clear();
  lib->setSink(&mem);
  const library::ImportReport rep = lib->importDisksTxt(fromFile ? text.c_str() : media::builtinDisksTxt());
  const int sys = addProgramDisks();
  const int loose = fsOk ? addLooseImages() : 0;
  CONSOLE.printf("library: new, from %s: %d collections, %d disks; %d system disks, %d other images\n",
                 fromFile ? "/disks.txt" : "the built-in list", rep.collectionsAdded, rep.disksAdded, sys, loose);
  for (const string &w : rep.warnings) CONSOLE.printf("  ! disks.txt %s\n", w.c_str());
  if (!fsOk) {
    lib->setSink(&nullSink);
    return;
  }
  mkdirs("/db");
  string journal;
  const size_t bytes = lib->compact([&](const string &line) {
    journal += line;
    journal += '\n';
  });
  if (writeWhole(JOURNAL_NEW, journal) &&
      rename(media::fullPath(JOURNAL_NEW).c_str(), media::fullPath(JOURNAL).c_str()) == 0) {
    lib->compacted(bytes);
    lib->setSink(&fileSink);
    if (fromFile) rename(media::fullPath("/disks.txt").c_str(), media::fullPath("/disks.txt.imported").c_str());
  } else {
    problem = "The library couldn't be written to storage. Changes last until the next restart.";
    CONSOLE.printf("  ! library: %s\n", problem.c_str());
    lib->setSink(&nullSink);
  }
}

void load() {
  problem.clear();
  journalLines = skippedLines = 0;
  lib->lock("");
  if (!fsOk) {
    problem = "The drive's storage isn't working, so changes last until the next restart.";
    firstBoot();
    return;
  }
  if (!exists(JOURNAL)) {
    firstBoot();
  } else {
    bool cleanEnd;
    const uint32_t t0 = millis();
    const library::ReplayReport r = replayFile(&cleanEnd);
    journalLines = r.lines;
    skippedLines = r.skipped;
    if (!r.ok) {
      // Newer firmware wrote it: keep the file as it is, run with an empty library.
      problem = r.error;
      lib->lock(r.error);
      lib->setSink(nullptr);
      CONSOLE.printf("  ! library: %s\n", r.error.c_str());
      return;
    }
    lib->setSink(&fileSink);
    CONSOLE.printf("library: %u disks, %u collections from %s (%u lines, %u bytes) in %lu ms\n",
                   (unsigned)lib->diskCount(), (unsigned)lib->collectionCount(), JOURNAL, (unsigned)r.lines,
                   (unsigned)r.bytes, (unsigned long)(millis() - t0));
    if (r.skipped) {
      string at;
      for (size_t n : r.skippedLines) at += (at.empty() ? "" : ", ") + std::to_string(n);
      CONSOLE.printf("  ! library: skipped %u damaged line(s) (line %s): the change in each was lost\n",
                     (unsigned)r.skipped, at.c_str());
    }
    // A torn last line must go before the next append lands on it.
    if (r.skipped || !cleanEnd) compactNow(nullptr);
    if (const int n = addProgramDisks()) CONSOLE.printf("library: %d new system disk(s)\n", n);
  }
  checkAllMissing();
  if (lib->shouldCompact()) compactNow(nullptr);
}

// ------------------------------------------------------------------ background checks
// One disk per call, in the storage task's spare time: size, CRC32, SHA-1, volume name, DOS type.
bool pickCheck(string *id, string *path) {
  Lock l;
  const bool unsaved = media::unsaved();
  for (const Disk *d : lib->disks()) {
    const string i = S(d->id);
    if (failed_.count(i) || missing_.count(i)) continue;
    const bool stale = stale_.count(i) != 0;
    if (!stale && !d->sha1.empty()) continue;
    const bool inUse = media::fileInUse(S(d->path));
    // A file in the drive may lag behind its RAM copy: check it once it's out (or saved).
    if (inUse && (stale || unsaved)) continue;
    *id = i;
    *path = S(d->path);
    return true;
  }
  return false;
}

// The catalogue title of a CRC32: the one title holding it ("" when none, or a pack of several).
// Maps the catalogue: call it with no lock held.
catalogue::Match recognise(uint32_t crc) {
  if (!catalogue::present()) return {};
  const std::vector<catalogue::Match> m = catalogue::lookup(crc, 2);
  return m.size() == 1 ? m[0] : catalogue::Match{};
}

// Sets the link when the disk has none and the user hasn't cleared it.
bool link(Disk &n, const Disk &d, const catalogue::Match &m) {
  if (m.title.id.empty() || !d.catalogue.empty() || d.catalogueNone) return false;
  n.catalogue.assign(m.title.id);
  n.catalogueDisk = m.disk;
  n.catalogueOf = m.of;
  return true;
}

// Returns false when there was nothing to check.
bool checkOne() {
  string id, path;
  if (!pickCheck(&id, &path)) return false;
  const bool program = diskset::isProgramImage(path);
  const long size = program ? media::programSize(path) : sizeOf(path);
  if (size <= 0) {
    Lock l;
    failed_.insert(id);
    return true;
  }
  // The file stays open only while fileMtx is held, and never with the library lock (the
  // Trashcan takes the library lock, then fileMtx, to move or delete a file).
  xSemaphoreTake(fileMtx, portMAX_DELAY);
  std::unique_ptr<sdcard::Busy> busy;
  if (onSd(path)) {
    busy.reset(new sdcard::Busy);
    if (!*busy) {  // the card went: its disks are marked missing, and checked when it's back
      xSemaphoreGive(fileMtx);
      return true;
    }
  }
  FILE *f = program ? nullptr : fopen(media::fullPath(path).c_str(), "rb");
  constexpr uint32_t CHUNK = 8192;
  // PSRAM: heap_caps_malloc(MALLOC_CAP_8BIT) alone would take internal RAM first.
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_8BIT);
  uint8_t boot[512] = {}, root[512] = {};
  const uint32_t rootAt = (uint32_t)size / 2;  // the root block sits in the middle of an ADF
  adffmt::Sha1 sha;
  uint32_t crc = 0;
  bool ok = buf != nullptr && (program || f), unreadable = !program && !f;
  for (uint32_t off = 0; ok && off < (uint32_t)size;) {
    // A load or save is waiting, or the Trashcan wants a file: give way, try again later.
    if (media::storageQueued() || fileWanted > 0) {
      ok = false;
      break;
    }
    const uint32_t n = std::min<uint32_t>(CHUNK, (uint32_t)size - off);
    ok = program ? media::readProgram(path, off, buf, n) : fread(buf, 1, n, f) == n;
    if (!ok) {
      unreadable = true;
      break;
    }
    crc = adffmt::crc32(buf, n, crc);
    sha.update(buf, n);
    if (off == 0) memcpy(boot, buf, std::min<uint32_t>(512, n));
    if (rootAt >= off && rootAt + 512 <= off + n) memcpy(root, buf + (rootAt - off), 512);
    off += n;
    taskYIELD();
  }
  if (f) fclose(f);
  busy.reset();
  xSemaphoreGive(fileMtx);
  heap_caps_free(buf);
  if (unreadable) {
    Lock l;
    failed_.insert(id);
  }
  if (!ok) return true;
  // Volume name and DOS type, from the boot and root blocks seen on the way.
  const bool adf = size == amfm::DD_IMAGE_BYTES || size == amfm::HD_IMAGE_BYTES;
  string volume, dos;
  if (adf) {
    struct Blocks {
      const uint8_t *root;
      uint32_t rootBlock;
    } b{root, (uint32_t)size / 512 / 2};
    adfdir::ReadBlock rb = [](void *ctx, uint32_t n, uint8_t *out) {
      const Blocks *bl = (const Blocks *)ctx;
      if (n != bl->rootBlock) return false;
      memcpy(out, bl->root, 512);
      return true;
    };
    if (adfdir::volumeName(rb, &b, (uint32_t)size / 512, volume)) volume = adfdir::latin1ToUtf8(volume);
    else volume.clear();
    if (memcmp(boot, "DOS", 3) == 0) dos = adfdir::dosTypeName(boot[3]);
  }
  const catalogue::Match cat = recognise(crc);  // before the lock: it maps the catalogue
  Lock l;
  catLooked_[id] = adffmt::crcHex(crc);
  const Disk *d = lib->disk(id);
  if (!d || !d->trashed.empty() || S(d->path) != path) return true;  // changed meanwhile: next time
  Disk n(*d);
  n.bytes = (uint32_t)size;
  n.hd = size == amfm::HD_IMAGE_BYTES;
  n.crc32.assign(adffmt::crcHex(crc));
  n.sha1.assign(sha.hex());
  n.volume.assign(volume);
  n.dos.assign(dos);
  const bool linked = link(n, *d, cat);  // the link is kept when the bytes change: it says what the disk is
  stale_.erase(id);
  if (!linked && n.bytes == d->bytes && n.hd == d->hd && n.crc32 == d->crc32 && n.sha1 == d->sha1 &&
      n.volume == d->volume && n.dos == d->dos)
    return true;  // unchanged: nothing to write
  if (lib->putDisk(n).ok()) {
    if (linked)
      CONSOLE.printf("library: %s is %s, disk %u%s%s (catalogue)\n", S(n.name).c_str(), cat.title.name.c_str(),
                     cat.disk, cat.of ? " of " : "", cat.of ? std::to_string(cat.of).c_str() : "");
    recount();
    rev_++;
  } else {
    failed_.insert(id);
  }
  return true;
}

// Disks whose CRC32 is known but have no catalogue link: looked up once per CRC32 per boot (a
// catalogue flashed after they were checked, say). A few per call, in the storage task's spare
// time. Returns false when there was nothing to do.
bool recogniseSome() {
  if (!catalogue::present()) return false;
  std::vector<std::pair<string, string>> todo;  // disk id, CRC32
  {
    Lock l;
    for (const Disk *d : lib->disks()) {
      if (d->crc32.empty() || !d->catalogue.empty() || d->catalogueNone) continue;
      const auto it = catLooked_.find(S(d->id));
      if (it != catLooked_.end() && it->second == S(d->crc32)) continue;
      todo.emplace_back(S(d->id), S(d->crc32));
      if (todo.size() >= 8) break;
    }
  }
  if (todo.empty()) return false;
  for (const auto &t : todo) {
    const catalogue::Match m = recognise((uint32_t)strtoul(t.second.c_str(), nullptr, 16));
    Lock l;
    catLooked_[t.first] = t.second;
    const Disk *d = lib->disk(t.first);
    if (!d || !d->trashed.empty() || S(d->crc32) != t.second) continue;
    Disk n(*d);
    if (!link(n, *d, m)) continue;
    if (lib->putDisk(n).ok()) {
      CONSOLE.printf("library: %s is %s, disk %u%s%s (catalogue)\n", S(d->name).c_str(), m.title.name.c_str(),
                     m.disk, m.of ? " of " : "", m.of ? std::to_string(m.of).c_str() : "");
      recount();
      rev_++;
    }
  }
  return true;
}

// Maintenance (a restore, a factory reset): the library refuses changes and the storage task's
// spare-time work stops. idleMtx is held for each spare-time step, so freeze() can wait for the
// one in progress.
std::atomic<bool> frozen{false};
SemaphoreHandle_t idleMtx;
string lockedBefore;  // the library's own lock reason (newer journal) to put back on thaw

void idleStep();

void idleWork() {
  if (frozen) return;
  xSemaphoreTake(idleMtx, portMAX_DELAY);
  if (!frozen) idleStep();
  xSemaphoreGive(idleMtx);
}

void idleStep() {
  if (saveTouch()) return;  // first, and one a step: the main loop gets the library lock in between
  bool doCompact;
  {
    Lock l;
    doCompact = lib->shouldCompact() && !problem.size() && lib->lockedWhy().empty();
  }
  if (doCompact) {
    compactNow(nullptr);
    return;
  }
  if (importStep() || placeOne() || unshareOne() || labels::idleStep()) return;
  if (!checkOne()) recogniseSome();
}

// The SD card came or went (SD task): its disks' missing flags again. A stat per disk, without
// the library lock, yielding every 20; failed checks of its disks are tried again.
void recheckSd(bool mountedNow) {
  std::vector<std::pair<string, string>> sd;  // id, path
  {
    Lock l;
    for (const Disk *d : lib->disks())
      if (onSd(S(d->path))) sd.emplace_back(S(d->id), S(d->path));
  }
  std::vector<bool> gone(sd.size(), true);
  for (size_t i = 0; mountedNow && i < sd.size(); i++) {
    gone[i] = !exists(sd[i].second);
    if (i % 20 == 19) vTaskDelay(1);
  }
  Lock l;
  for (size_t i = 0; i < sd.size(); i++) {
    if (gone[i]) missing_.insert(sd[i].first);
    else missing_.erase(sd[i].first);
    if (mountedNow) failed_.erase(sd[i].first);
  }
  if (!sd.empty()) rev_++;
  if (!sd.empty()) CONSOLE.printf("library: %u disk(s) on the SD card, %u missing\n", (unsigned)sd.size(),
                                  (unsigned)std::count(gone.begin(), gone.end(), true));
}

void onFlushed(const string &path) {
  Lock l;
  if (const Disk *d = lib->diskByPath(path)) stale_.insert(S(d->id));
}

// ------------------------------------------------------------------ the collection in the drive
string loadLast() {
  nvs_handle_t h;
  string v;
  if (nvs_open("ard", NVS_READONLY, &h) != ESP_OK) return v;
  size_t n = 0;
  if (nvs_get_str(h, LAST_KEY, nullptr, &n) == ESP_OK && n > 1) {
    v.resize(n);
    nvs_get_str(h, LAST_KEY, &v[0], &n);
    v.resize(n - 1);
  }
  nvs_close(h);
  return v;
}

void saveLast(const string &id) {
  nvs_handle_t h;
  if (nvs_open("ard", NVS_READWRITE, &h) != ESP_OK) return;
  if (nvs_set_str(h, LAST_KEY, id.c_str()) == ESP_OK) nvs_commit(h);
  nvs_close(h);
}

string lastSeen;     // the collection last seen in the drive
string lastStored;   // drive.lastColl as stored

// "Last inserted" and "last seen" times waiting to be saved. A journal write takes 43-124 ms
// (measured on 0.116), so the main loop (LEDs, button, touch logo) only queues them and the
// storage task writes them. Saved in order; one already waiting moves to the back.
struct Touch {
  bool tag;   // a tag's lastSeen, else a collection's lastInserted
  string id;
};
std::mutex touchMtx;   // guards touches; never held while saving
std::mutex savingMtx;  // one save at a time, so they stay in order; taken before the library lock
std::vector<Touch> touches;

void queueTouch(bool tag, const string &id) {
  std::lock_guard<std::mutex> l(touchMtx);
  touches.erase(std::remove_if(touches.begin(), touches.end(),
                               [&](const Touch &t) { return t.tag == tag && t.id == id; }),
                touches.end());
  touches.push_back({tag, id});
}

// Saves the oldest one. False if none was waiting.
bool saveTouch() {
  std::lock_guard<std::mutex> s(savingMtx);
  Touch t;
  {
    std::lock_guard<std::mutex> l(touchMtx);
    if (touches.empty()) return false;
    t = touches.front();
    touches.erase(touches.begin());
  }
  Lock l;
  if (t.tag) {
    const Result r = lib->touchTag(t.id);
    if (r.ok() && !r.id.empty()) changed();
  } else if (lib->touchInserted(t.id).ok()) {
    rev_++;
  }
  return true;
}

// ------------------------------------------------------------------ console
using console::Args;
using console::Out;

string flags(const Disk &d) {
  string f;
  if (d.system) f += " system";
  else if (d.readOnly) f += " read-only";
  if (d.hd) f += " HD";
  if (missing_.count(S(d.id))) f += " MISSING";
  if (!d.trashed.empty()) f += " in-Trashcan";
  return f;
}

// "Deluxe Paint V v5.2 (Application, 1995), disk 2 of 4" for a catalogue ID; the ID alone while
// the catalogue is off. Maps the catalogue (the library lock may be held: it comes first).
string catalogueText(const string &id, int disk, int of) {
  catalogue::Title t;
  string s = catalogue::title(id, &t)
                 ? t.name + " (" + amigadb::typeName(t.type) + (t.year ? ", " + std::to_string(t.year) : "") + ")"
                 : "ID " + id + (catalogue::present() ? " (not in the catalogue)" : "");
  if (disk) s += ", disk " + std::to_string(disk) + (of ? " of " + std::to_string(of) : "");
  return s;
}

void printDisk(Out &out, const Disk &d) {
  out.printf("%s  %s\n", d.id.c_str(), d.name.c_str());
  out.printf("  file      %s%s\n", d.path.c_str(), flags(d).c_str());
  if (!d.title.empty()) out.printf("  title     %s\n", d.title.c_str());
  if (d.bytes) out.printf("  size      %lu bytes\n", (unsigned long)d.bytes);
  if (!d.volume.empty() || !d.dos.empty()) out.printf("  volume    %s (%s)\n", d.volume.c_str(), d.dos.empty() ? "not DOS" : d.dos.c_str());
  if (!d.crc32.empty()) out.printf("  crc32     %s   sha1 %s\n", d.crc32.c_str(), d.sha1.c_str());
  else out.println("  checks    not made yet");
  if (!d.catalogue.empty()) {
    out.printf("  catalogue %s\n", catalogueText(S(d.catalogue), d.catalogueDisk, d.catalogueOf).c_str());
  } else if (d.catalogueNone) {
    out.println("  catalogue none (cleared by hand)");
  } else if (!d.crc32.empty() && catalogue::present()) {
    const auto m = catalogue::lookup((uint32_t)strtoul(d.crc32.c_str(), nullptr, 16), 8);
    if (m.empty()) out.println("  catalogue not recognised (its CRC32 isn't in the catalogue)");
    for (const catalogue::Match &x : m)
      out.printf("  catalogue could be %s\n", catalogueText(x.title.id, x.disk, x.of).c_str());
  }
  string used;
  for (const Collection *c : lib->collectionsUsing(d.id)) used += (used.empty() ? "" : ", ") + S(c->name) + " (" + S(c->id) + ")";
  out.printf("  in        %s\n", used.empty() ? "no collection" : used.c_str());
  if (!d.notes.empty()) out.printf("  notes     %s\n", d.notes.c_str());
  out.printf("  added     %s   updated %s\n", d.added.empty() ? "?" : d.added.c_str(), d.updated.empty() ? "?" : d.updated.c_str());
}

bool cmdDisk(const Args &a, Out &out) {
  Lock l;
  if (a.size() > 1) {
    if (const Disk *d = lib->disk(a.rest)) {
      printDisk(out, *d);
      return true;
    }
  }
  const std::vector<string> ids = lib->search(a.rest);
  for (const string &id : ids) {
    const Disk *d = lib->disk(id);
    out.printf("  %-6s %-32s %s%s\n", d->id.c_str(), d->name.c_str(), d->path.c_str(), flags(*d).c_str());
  }
  out.printf("  %u disk%s%s\n", (unsigned)ids.size(), ids.size() == 1 ? "" : "s", a.rest.empty() ? "" : " found");
  return true;
}

bool cmdColl(const Args &a, Out &out) {
  Lock l;
  const Collection *c = a.size() > 1 ? lib->collectionByName(a.rest) : nullptr;
  if (!c && a.size() > 1) c = lib->collection(a.rest);
  if (c) {
    out.printf("%s  %s%s\n", c->id.c_str(), c->name.c_str(), c->trashed.empty() ? "" : "  (in the Trashcan)");
    if (!c->title.empty()) out.printf("  title %s\n", c->title.c_str());
    if (!c->catalogueId.empty()) out.printf("  catalogue %s\n", catalogueText(S(c->catalogueId), 0, 0).c_str());
    const string why = lib->blockedReason(*c);
    if (!why.empty()) out.printf("  ! %s\n", why.c_str());
    int n = 1;
    for (const library::Str &id : c->disks) {
      const Disk *d = lib->disk(id);
      if (d) out.printf("  %2d  %-6s %-28s %s%s\n", n++, d->id.c_str(), d->name.c_str(), d->path.c_str(), flags(*d).c_str());
      else out.printf("  %2d  %s (no such disk)\n", n++, id.c_str());
    }
    return true;
  }
  if (a.size() > 1) {
    out.printf("  no collection '%s' (type 'coll' for the list)\n", a.rest.c_str());
    return true;
  }
  for (const Collection *x : lib->collections()) {
    const string why = lib->blockedReason(*x);
    out.printf("  %-6s %-24s %u disk%s%s\n", x->id.c_str(), x->name.c_str(), (unsigned)x->disks.size(),
               x->disks.size() == 1 ? "" : "s", why.empty() ? "" : "  (can't be inserted: a disk is in the Trashcan)");
  }
  out.printf("  %u collections\n", (unsigned)lib->collectionCount());
  return true;
}

bool cmdTrash(const Args &a, Out &out) {
  if (a[1] == "empty") {
    EmptyReport rep;
    const Result r = emptyTrash(&rep);
    out.printf("  %s\n", r.message.c_str());
    for (const string &p : rep.problems) out.printf("  ! %s\n", p.c_str());
    return true;
  }
  if (a.size() > 1) return false;
  const uint64_t bytes = trashBytes();
  Lock l;
  for (const Disk *d : lib->disks(true)) out.printf("  disk  %-6s %-28s %s  (since %s)\n", d->id.c_str(), d->name.c_str(), d->path.c_str(), d->trashed.c_str());
  for (const Collection *c : lib->collections(true)) out.printf("  coll  %-6s %-28s (since %s)\n", c->id.c_str(), c->name.c_str(), c->trashed.c_str());
  out.printf("  %u disks, %u collections in the Trashcan; %lu KB\n", (unsigned)lib->diskCount(true),
             (unsigned)lib->collectionCount(true), (unsigned long)(bytes / 1024));
  return true;
}

bool cmdLibrary(const Args &a, Out &out) {
  if (a[1] == "stats" || a.size() == 1) {
    const Stats s = stats();
    out.printf("library: %u disks, %u collections, %u tags; Trashcan %u disks, %u collections\n", (unsigned)s.disks,
               (unsigned)s.collections, (unsigned)s.tags, (unsigned)s.trashDisks, (unsigned)s.trashCollections);
    out.printf("journal: %s  %u bytes (%u live), %u lines read at boot, %u skipped; %lu compactions%s%s\n", JOURNAL,
               (unsigned)s.journalBytes, (unsigned)s.liveBytes, (unsigned)s.journalLines, (unsigned)s.skippedLines,
               (unsigned long)s.compactions, s.lastCompaction.empty() ? "" : ", last ", s.lastCompaction.c_str());
    out.printf("checks waiting: %u   rev %lu\n", (unsigned)s.pendingChecks, (unsigned long)rev());
    if (!s.saved) out.printf("  ! not saved: %s\n", s.problem.c_str());
    return true;
  }
  if (a[1] == "compact") {
    string msg;
    compact(&msg);
    out.printf("  %s\n", msg.c_str());
    return true;
  }
  if (a[1] == "export") {
    out.print(exportText().c_str());
    return true;
  }
  if (a[1] == "rescan") {
    out.printf("  scan %d: looking for new image files (folders become collections); the result goes to the log\n", rescan());
    return true;
  }
  return false;
}

void registerCommands() {
  using namespace console;
  add({"coll", "[name|id]", "list the collections, or show one (its disks, in order)",
       "List the collections (groups of disks), or show the disks of one.", "drive", 0, cmdColl});
  add({"disk", "[id|search]", "show a disk, or search the library (name, title, volume, keywords, collections)",
       "Show a disk from the library, or find disks by name.", "storage", 0, cmdDisk});
  add({"trash", "[empty]", "list the Trashcan, or empty it (deletes the files)",
       "List the disks and collections in the Trashcan, or empty it for good.", "storage", 0, cmdTrash});
  add({"library", "stats|compact|export|rescan",
       "library counts and journal size; rewrite the journal; print it as disks.txt; import new image files (folders become collections)",
       "Library counts and maintenance.", "storage", 0, cmdLibrary});
}

void registerSettings() {
  settings::Registry &r = settings::registry();
  settings::Def d;
  d.key = "drive.startup";
  d.label = "At power-up";
  d.tip = "Which collection goes into the drive when it starts.";
  d.type = settings::Type::Enum;
  d.def = "first";
  d.options = {{"first", "First collection", "The first collection in your list."},
               {"last", "Last used", "The collection that was in the drive last time."},
               {"none", "Empty drive", "Start with no disk in the drive."}};
  d.order = 2;
  r.add(d);
}

}  // namespace

// ------------------------------------------------------------------ public

void begin(bool storageOk) {
  static PsramResource psram;
  mtx = xSemaphoreCreateRecursiveMutex();
  fileMtx = xSemaphoreCreateMutex();
  idleMtx = xSemaphoreCreateMutex();
  fsOk = storageOk;
  registerSettings();
  registerCommands();
  Lock l;
  lib = new Library(&psram);
  lib->setClock(isoNow);
  load();
  lastStored = loadLast();
  changed();
  media::setStorageHooks(idleWork, onFlushed);
  sdcard::onEvent([](sdcard::Event e, uint64_t, bool) {
    if (e != sdcard::Event::Unmounting) recheckSd(e == sdcard::Event::Mounted);
    if (e == sdcard::Event::Mounted) scanWanted = true;  // files copied onto the card on a PC
  });
  scanWanted = true;  // at power-up too
}

bool hasJournal() {
  struct stat st;
  return stat(media::fullPath(JOURNAL).c_str(), &st) == 0;
}

void read(const std::function<void(const Library &)> &fn) {
  Lock l;
  fn(*lib);
}

bool missing(const Disk &d) { return missing_.count(S(d.id)) != 0; }
uint32_t rev() { return rev_; }
Counts counts() { return {rev_, nDisks, nColls, nTrashDisks, nTrashColls}; }

Result putDisk(const Disk &d) {
  Lock l;
  Result r = lib->putDisk(d);
  if (r.ok()) {
    if (const Disk *n = lib->disk(r.id)) checkMissing(*n);
    changed();
  }
  return r;
}

namespace {
bool holds(const Collection &c, const string &diskId) {
  for (const library::Str &x : c.disks)
    if (S(x) == diskId) return true;
  return false;
}
}  // namespace

namespace {
void logNotes(const Result &r) {
  for (const string &n : r.notes) CONSOLE.printf("library: %s\n", n.c_str());
}
}  // namespace

Result putCollection(const Collection &c, int *copied) {
  if (copied) *copied = 0;
  Collection x(c);
  // File disks newly put into it that another collection holds: each gets a copy of its own.
  std::vector<size_t> need;
  {
    Lock l;
    const Collection *old = x.id.empty() ? nullptr : lib->collection(x.id);
    for (size_t i = 0; i < x.disks.size(); i++) {
      const string id = S(x.disks[i]);
      if (old && holds(*old, id)) continue;  // already in it (older sharing: the storage task copies)
      const Disk *d = lib->disk(id);
      if (!d || d->system || !d->trashed.empty() || !isFile(S(d->path))) continue;
      for (const Collection *o : lib->collectionsUsing(id))
        if (S(o->id) != S(x.id)) {
          need.push_back(i);
          break;
        }
    }
  }
  if (need.empty()) {
    Lock l;
    Result r = lib->putCollection(x);
    if (r.ok()) changed();
    logNotes(r);
    return r;
  }
  const string bad = Library::checkName(x.name, "The collection's name");
  if (!bad.empty()) return Result::fail(Err::Invalid, bad);
  std::vector<string> made;
  for (size_t i : need) {
    string nid, err, name = S(x.disks[i]);
    {
      Lock l;
      if (const Disk *d = lib->disk(name)) name = S(d->name);
    }
    if (!copyDisk(S(x.disks[i]), &nid, &err)) {
      for (const string &m : made) purge(Kind::Disk, m);
      return Result::fail(Err::Storage, name + " is in another collection, and the copy for this one couldn't be made: " + err);
    }
    x.disks[i].assign(nid);
    made.push_back(nid);
  }
  Lock l;
  Result r = lib->putCollection(x);
  if (!r.ok()) {
    for (const string &m : made) purge(Kind::Disk, m);
    return r;
  }
  changed();
  logNotes(r);
  if (copied) *copied = (int)made.size();
  CONSOLE.printf("library: %u disk(s) copied for %s (a disk's file belongs to one collection)\n", (unsigned)made.size(),
                 S(x.name).c_str());
  return r;
}

Result putTag(const library::Tag &t) {
  Lock l;
  Result r = lib->putTag(t);
  if (r.ok()) changed();
  return r;
}

Result setLabel(const string &collId, const string &path) {
  Lock l;
  Result r = lib->setCollectionLabel(collId, path);
  if (r.ok()) changed();
  return r;
}

void touchTag(const string &uid) { queueTouch(true, uid); }


namespace {
// A disk that is in the drive, or part of the collection in the drive, stays put.
Result inDrive(const Disk &d) {
  const string path = S(d.path);
  if (media::fileInUse(path))
    return Result::fail(Err::InUse, S(d.name) + " is in the drive (or still being saved). Eject it first.");
  const media::Status st = media::status();
  if (st.setId != "quick")
    for (const string &p : st.disks)
      if (p == path)
        return Result::fail(Err::InUse, S(d.name) + " is part of the collection in the drive (" + st.setName + "). Eject it first.");
  return {};
}
}  // namespace

Result trash(Kind k, const string &id) {
  Lock l;
  if (k != Kind::Disk) {
    Result r = lib->trash(k, id);  // a collection in the drive is ejected by setSets()
    if (r.ok()) changed();
    return r;
  }
  const Disk *d = lib->disk(id);
  if (!d || d->system || !d->trashed.empty()) return lib->trash(k, id);  // its error
  Result busy = inDrive(*d);
  if (!busy.ok()) return busy;
  FileLock fl;  // not while a background check has the file open
  const string from = S(d->path), to = trashPathOf(*d);
  if (onSd(from) && !sdcard::mounted())
    return Result::fail(Err::Storage, string(sdcard::notIn()) + " The disk's file is on it, so it can't go to the Trashcan yet.");
  bool moved = false;
  if (isFile(from) && exists(from)) {
    mkdirs(trashDirOf(from));
    if (!renameFile(from, to))
      return Result::fail(Err::Storage, "The disk's file couldn't be moved to the Trashcan, so nothing was changed.");
    moved = true;
  }
  Result r = lib->trash(k, id);
  if (!r.ok() && moved) renameFile(to, from);
  if (r.ok() && moved) removeEmptyDirs(string(storepath::dirName(from)), storage::imagesDir(storepath::volumeOf(from)));
  if (r.ok()) changed();
  return r;
}

Result restore(Kind k, const string &id) {
  Lock l;
  if (k != Kind::Disk) {
    Result r = lib->restore(k, id);
    if (r.ok()) changed();
    return r;
  }
  const Disk *d = lib->disk(id);
  if (!d || d->trashed.empty()) return lib->restore(k, id);  // its error
  FileLock fl;
  const string from = trashPathOf(*d), orig = S(d->path);
  string to = orig;
  for (int n = 1; n < 100 && (exists(to) || lib->diskByPath(to)); n++) to = restoredName(orig, n);
  bool moved = false;
  if (onSd(orig) && !sdcard::mounted())
    return Result::fail(Err::Storage, string(sdcard::notIn()) + " The disk's file is on it, so it can't come back yet.");
  if (isFile(to) && exists(from)) {
    if (!renameFile(from, to))
      return Result::fail(Err::Storage, "The disk's file couldn't be moved back from the Trashcan, so nothing was changed.");
    moved = true;
  }
  Result r = lib->restore(k, id, to == orig ? "" : to);
  if (!r.ok() && moved) renameFile(to, from);
  if (r.ok()) {
    if (const Disk *n = lib->disk(id)) checkMissing(*n);
    changed();
  }
  return r;
}

Result purge(Kind k, const string &id) {
  Lock l;
  string file, label;
  if (k == Kind::Collection)
    if (const Collection *c = lib->collection(id)) label = S(c->label);
  if (onSd(label) && !sdcard::mounted())
    return Result::fail(Err::Storage, string(sdcard::notIn()) + " The collection's label is on it, so it can't be deleted yet.");
  if (k == Kind::Disk) {
    const Disk *d = lib->disk(id);
    if (d && !d->system) {
      if (d->trashed.empty()) {
        Result busy = inDrive(*d);
        if (!busy.ok()) return busy;
        file = S(d->path);
      } else {
        file = trashPathOf(*d);
      }
    }
  }
  if (onSd(file) && !sdcard::mounted())
    return Result::fail(Err::Storage, string(sdcard::notIn()) + " The disk's file is on it, so it can't be deleted yet.");
  Result r = lib->purge(k, id);
  if (!r.ok()) return r;
  logNotes(r);
  labels::deleteFiles(label);  // the label, its thumbnail and candidate, and the empty folder
  if (isFile(file) && exists(file)) {
    FileLock fl;
    if (!deleteFile(file)) CONSOLE.printf("  ! library: %s couldn't be deleted\n", file.c_str());
    else removeEmptyDirs(string(storepath::dirName(file)), storage::imagesDir(storepath::volumeOf(file)));
  }
  missing_.erase(id);
  stale_.erase(id);
  changed();
  return r;
}

Result checkMove(const string &id, storepath::Volume to, string *name, string *fromVolume) {
  Lock l;
  const Disk *d = lib->disk(id);
  if (!d) return Result::fail(Err::NotFound, "There's no disk " + id + ".");
  if (name) *name = S(d->name);
  const string p = S(d->path);
  if (fromVolume) *fromVolume = storepath::volumeName(storepath::volumeOf(p));
  if (d->system) return Result::fail(Err::System, S(d->name) + " is part of the firmware: it can't be moved.");
  if (!d->trashed.empty()) return Result::fail(Err::Conflict, S(d->name) + " is in the Trashcan. Put it back first.");
  if (to != storepath::Volume::Internal && to != storepath::Volume::Sd)
    return Result::fail(Err::Invalid, "A disk can move to the SD card (sd) or the drive's memory (internal).");
  if (storepath::volumeOf(p) == to)
    return Result::fail(Err::Conflict, S(d->name) + (to == storepath::Volume::Sd ? " is already on the SD card." : " is already in the drive's memory."));
  if ((to == storepath::Volume::Sd || onSd(p)) && !sdcard::mounted()) return Result::fail(Err::Storage, sdcard::notIn());
  if (to == storepath::Volume::Internal && !fsOk) return Result::fail(Err::Storage, "The drive's own storage isn't working.");
  if (missing_.count(id)) return Result::fail(Err::NotFound, "The disk's file isn't there, so there's nothing to move.");
  return inDrive(*d);
}

Result moveDisk(const string &id, storepath::Volume to, const std::function<bool(uint64_t, uint64_t)> &progress,
                string *newPath, bool *cancelled) {
  *cancelled = false;
  Result c = checkMove(id, to);
  if (!c.ok()) return c;
  string src, recCrc;
  {
    Lock l;
    const Disk *d = lib->disk(id);
    src = S(d->path);
    recCrc = S(d->crc32);
  }
  const long size = sizeOf(src);
  if (size <= 0) return Result::fail(Err::NotFound, "The disk's file isn't there, so there's nothing to move.");
  const bool toSd = to == storepath::Volume::Sd;
  const uint64_t freeB = toSd ? sdcard::info().freeB : storage::internalSpace().freeB;
  if (freeB < (uint64_t)size + 64 * 1024)
    return Result::fail(Err::Storage, toSd ? "There isn't enough free space on the SD card."
                                           : "There isn't enough space in the drive's memory. Empty the Trashcan, or move other disks to the SD card first.");
  string dst;
  {
    Lock l;
    // Into its collection's folder on the other volume (images/<collection>/<file>).
    const Disk *d = lib->disk(id);
    string want = d ? lib->placeFor(*d, storage::imagesDir(to), lib->folders()) : "";
    if (want.empty()) want = storepath::join(storage::imagesDir(to), storepath::fileName(src));
    mkdirs(string(storepath::dirName(want)));
    dst = storepath::uniquePath(want, [&](const string &p) { return lib->diskByPath(p) != nullptr || exists(p) || exists(p + ".part"); });
  }
  if (dst.empty()) return Result::fail(Err::Storage, "No free file name was found for the copy.");
  const string part = dst + ".part";
  // Every file operation on the card below runs under one Busy.
  sdcard::Busy busy;
  if (!busy) return Result::fail(Err::Storage, sdcard::notIn());
  constexpr uint32_t CHUNK = 32 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) return Result::fail(Err::Storage, "The drive is short of memory. Try again in a moment.");
  FILE *in = fopen(media::fullPath(src).c_str(), "rb");
  FILE *out = in ? fopen(media::fullPath(part).c_str(), "wb") : nullptr;
  string why;
  uint32_t crc = 0, done = 0;
  if (!in) why = "The disk's file couldn't be opened.";
  else if (!out) why = toSd ? "The copy couldn't be created on the SD card." : "The copy couldn't be created in the drive's memory.";
  // Written at the full size in one pass, so FAT allocates the clusters together.
  while (why.empty() && done < (uint32_t)size) {
    const uint32_t n = std::min<uint32_t>(CHUNK, (uint32_t)size - done);
    if (fread(buf, 1, n, in) != n) why = "The disk's file couldn't be read.";
    else if (fwrite(buf, 1, n, out) != n) why = toSd ? "Writing to the SD card failed." : "Writing to the drive's memory failed.";
    if (!why.empty()) break;
    crc = adffmt::crc32(buf, n, crc);
    done += n;
    if (!progress(done, (uint64_t)size)) {
      *cancelled = true;
      why = "Stopped.";
    }
  }
  if (out) {
    if (why.empty() && (fflush(out) != 0 || fsync(fileno(out)) != 0)) why = "Saving the copy failed.";
    if (fclose(out) != 0 && why.empty()) why = "Saving the copy failed.";
  }
  if (in) fclose(in);
  // Read the copy back: it must match what was read. If that differs from the CRC32 the library
  // knows, read the original once more: the same answer twice means the record was out of date
  // (a save whose re-check a restart cut short), not a bad read.
  auto crcOf = [&](const string &path, uint32_t *got) {
    uint32_t c = 0;
    *got = 0;
    FILE *f = fopen(media::fullPath(path).c_str(), "rb");
    for (size_t n; f && (n = fread(buf, 1, CHUNK, f)) > 0; *got += n) c = adffmt::crc32(buf, n, c);
    if (f) fclose(f);
    return c;
  };
  bool recordStale = false;
  if (why.empty()) {
    uint32_t got = 0;
    const uint32_t back = crcOf(part, &got);
    if (got != (uint32_t)size || back != crc) {
      why = "The copy didn't match the original, so nothing was changed. Try again; if it keeps failing, the card may be faulty.";
    } else if (!recCrc.empty() && recCrc != adffmt::crcHex(crc)) {
      uint32_t again = 0;
      if (crcOf(src, &again) == crc && again == (uint32_t)size) recordStale = true;
      else why = "The original couldn't be read the same way twice, so nothing was changed. Try again.";
    }
  }
  heap_caps_free(buf);
  if (why.empty() && rename(media::fullPath(part).c_str(), media::fullPath(dst).c_str()) != 0)
    why = "The copy couldn't be renamed.";
  if (!why.empty()) {
    unlink(media::fullPath(part).c_str());
    if (toSd) sdcard::noteWritten();
    return Result::fail(Err::Storage, why);
  }
  if (toSd) sdcard::noteWritten();
  // Point the record at the copy, unless the disk changed or went into the drive meanwhile.
  {
    Lock l;
    const Disk *d = lib->disk(id);
    Result r;
    if (!d || !d->trashed.empty() || S(d->path) != src) r = Result::fail(Err::Conflict, "The disk changed while it was being moved, so nothing was changed.");
    else r = inDrive(*d);
    if (r.ok()) {
      Disk n(*d);
      n.path.assign(dst);
      if (n.crc32.empty() || recordStale) n.crc32.assign(adffmt::crcHex(crc));
      r = lib->putDisk(n);
    }
    if (!r.ok()) {
      unlink(media::fullPath(dst).c_str());
      return r;
    }
    if (recordStale) {
      stale_.insert(id);  // SHA-1, volume name: checked again in the background
      CONSOLE.printf("  library: %s's checks were out of date; made again\n", id.c_str());
    }
    if (const Disk *n = lib->disk(id)) checkMissing(*n);
    changed();
  }
  {
    FileLock fl;  // not while a background check has the original open
    if (!deleteFile(src)) CONSOLE.printf("  ! library: %s couldn't be deleted after the move\n", src.c_str());
  }
  removeEmptyDirs(string(storepath::dirName(src)), storage::imagesDir(storepath::volumeOf(src)));
  *newPath = dst;
  return {};
}

// ------------------------------------------------------------------ new image files
string roomFor(storepath::Volume v, uint64_t n) {
  if (v == storepath::Volume::Sd) {
    if (!sdcard::mounted()) return sdcard::notIn();
    if (sdcard::info().freeB < n + 64 * 1024) return "There isn't enough free space on the SD card.";
    return "";
  }
  if (v != storepath::Volume::Internal) return "New disks go to the drive's memory or the SD card.";
  if (!fsOk) return "The drive's own storage isn't working.";
  if (storage::internalSpace().freeB < n + 64 * 1024)
    return "There isn't enough space in the drive's memory. Empty the Trashcan, or put an SD card in.";
  return "";
}

namespace {
// A whole file, in 32 KB pieces, fsync'ed (SD: under sdcard::Busy). False if it couldn't be.
bool writeImageFile(const string &path, const uint8_t *data, size_t n) {
  std::unique_ptr<sdcard::Busy> busy;
  if (onSd(path)) {
    busy.reset(new sdcard::Busy);
    if (!*busy) return false;
  }
  FILE *f = fopen(media::fullPath(path).c_str(), "wb");
  if (!f) return false;
  bool ok = true;
  for (size_t off = 0; ok && off < n;) {
    const size_t k = std::min<size_t>(32 * 1024, n - off);
    ok = fwrite(data + off, 1, k, f) == k;
    off += k;
    taskYIELD();
  }
  ok = fflush(f) == 0 && ok;
  ok = fsync(fileno(f)) == 0 && ok;
  ok = fclose(f) == 0 && ok;
  return ok;
}
}  // namespace

Result addImage(const uint8_t *data, size_t n, NewImage &img, string *path, string *collErr) {
  const string room = roomFor(img.volume, n);
  if (!room.empty()) return Result::fail(Err::Storage, room);
  if (!img.collection.empty()) {
    Lock l;
    const Collection *c = lib->collection(img.collection);
    if (!c || !c->trashed.empty()) return Result::fail(Err::NotFound, "There's no collection " + img.collection + ".");
  }
  string dir = storage::imagesDir(img.volume);
  string dst;
  {
    Lock l;
    if (!img.collection.empty()) {  // straight into its collection's folder
      const auto folders = lib->folders();
      const auto it = folders.find(img.collection);
      if (it != folders.end()) dir = storepath::join(dir, it->second);
    }
    mkdirs(dir);
    dst = storepath::uniquePath(storepath::join(dir, img.fileName),
                                [&](const string &p) { return lib->diskByPath(p) != nullptr || exists(p) || exists(p + ".part"); });
  }
  if (dst.empty()) return Result::fail(Err::Storage, "No free file name was found for the disk.");
  const string bad = Library::checkPath(dst);
  if (!bad.empty()) return Result::fail(Err::Invalid, bad);
  const string part = dst + ".part";
  const bool sd = onSd(dst);
  bool ok = writeImageFile(part, data, n);
  if (ok) ok = renameFile(part, dst);
  if (!ok) {
    deleteFile(part);
    if (sd) sdcard::noteWritten();
    return Result::fail(Err::Storage, sd ? "Writing to the SD card failed." : "Writing to the drive's memory failed.");
  }
  if (sd) sdcard::noteWritten();
  Lock l;
  Disk d(img.disk);
  d.id.clear();
  d.path.assign(dst);
  d.bytes = (uint32_t)n;
  d.hd = n == amfm::HD_IMAGE_BYTES;
  Result r = lib->putDisk(d);
  if (!r.ok()) {
    deleteFile(dst);
    return r;
  }
  if (const Disk *x = lib->disk(r.id)) checkMissing(*x);
  catLooked_[r.id] = S(d.crc32);  // recognised by the caller already
  if (!img.collection.empty()) {
    const Collection *c = lib->collection(img.collection);
    Collection nc(*c);
    const size_t at = img.position > 0 && (size_t)img.position <= nc.disks.size() ? (size_t)img.position - 1 : nc.disks.size();
    nc.disks.insert(nc.disks.begin() + at, library::Str(r.id));
    const Result cr = lib->putCollection(nc);
    if (!cr.ok() && collErr) *collErr = cr.message;
  }
  changed();
  CONSOLE.printf("library: new disk %s (%s), %u bytes\n", r.id.c_str(), dst.c_str(), (unsigned)n);
  *path = dst;
  return r;
}

namespace {
// Image files under `dir` (a storage path), at most `depth` more folders down. SD: the caller
// holds sdcard::Busy.
void walkImages(const string &dir, int depth, std::vector<std::pair<string, uint32_t>> *out) {
  DIR *d = opendir(media::fullPath(dir).c_str());
  if (!d) return;
  std::vector<string> subdirs;
  while (struct dirent *e = readdir(d)) {
    const string name = e->d_name;
    if (name == "." || name == "..") continue;
    const string p = storepath::join(dir, name);
    struct stat st;
    if (stat(media::fullPath(p).c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      if (depth > 0) subdirs.push_back(p);
      continue;
    }
    if (name.size() < 5 || strcasecmp(name.c_str() + name.size() - 4, ".adf") != 0) continue;
    out->emplace_back(p, (uint32_t)st.st_size);
  }
  closedir(d);
  for (const string &s : subdirs) walkImages(s, depth - 1, out);
}
}  // namespace

Result importFile(const string &path) {
  const string bad = Library::checkPath(path);
  if (!bad.empty()) return Result::fail(Err::Invalid, bad);
  if (!isFile(path)) return Result::fail(Err::Invalid, "Only files in the drive's memory or on the SD card can be added.");
  if (sizeOf(path) <= 0) return Result::fail(Err::NotFound, "The file " + path + " isn't there.");
  string stem(storepath::fileName(path));
  if (stem.size() > 4 && strcasecmp(stem.c_str() + stem.size() - 4, ".adf") == 0) stem.resize(stem.size() - 4);
  const library::NameParts np = library::parseDiskName(stem);
  Lock l;
  if (const Disk *o = lib->diskByPath(path)) return Result::fail(Err::Conflict, S(o->name) + " already uses " + path + ".");
  Disk d;
  const string name = Library::cleanName(stem);
  d.name.assign(name.empty() ? "Disk" : name);
  d.title.assign(np.base);
  d.publisher.assign(np.publisher);
  d.year = np.year;
  d.path.assign(path);
  Result r = lib->putDisk(d);
  if (!r.ok()) {
    // The parsed details may not pass validation (a long title): the name and file are enough.
    d.title.clear();
    d.publisher.clear();
    d.year = 0;
    r = lib->putDisk(d);
  }
  if (!r.ok()) return r;
  if (const Disk *x = lib->disk(r.id)) checkMissing(*x);
  changed();
  return r;
}

// ------------------------------------------------------------------ the layout: files where they belong
namespace {
// Removes dir and its parents up to (not including) stop while they're empty.
void removeEmptyDirs(string dir, const string &stop) {
  while (dir.size() > stop.size() && dir.compare(0, stop.size() + 1, stop + "/") == 0) {
    std::unique_ptr<sdcard::Busy> b;
    if (onSd(dir)) {
      b.reset(new sdcard::Busy);
      if (!*b) return;
    }
    if (rmdir(media::fullPath(dir).c_str()) != 0) return;
    dir = string(storepath::dirName(dir));
  }
}

// Moves one file to where it belongs (lib/Library placeFor). Not a disk of the collection in the
// drive: media follows the inserted disk by its path. Returns false when every file is in place.
bool placeOne() {
  Lock l;
  const auto folders = lib->folders();
  string id, from, want;
  for (const Disk *d : lib->disks()) {
    const string i = S(d->id), p = S(d->path);
    if (!isFile(p) || missing_.count(i) || placeFailed_.count(i)) continue;
    const storepath::Volume v = storepath::volumeOf(p);
    if (v == storepath::Volume::Sd && !sdcard::mounted()) continue;
    const string w = lib->placeFor(*d, storage::imagesDir(v), folders);
    // FAT doesn't tell case apart: a folder "LEMMINGS" is the collection Lemmings' folder.
    if (w.empty() || w == p || (v == storepath::Volume::Sd && library::iequals(w, p))) continue;
    if (!inDrive(*d).ok()) continue;
    id = i;
    from = p;
    want = w;
    break;
  }
  if (id.empty()) return false;
  mkdirs(string(storepath::dirName(want)));
  const string dst = storepath::uniquePath(want, [&](const string &p) {
    return lib->diskByPath(p) != nullptr || exists(p) || exists(p + ".part");
  });
  FileLock fl;  // not while a background check has the file open
  if (dst.empty() || !renameFile(from, dst)) {
    placeFailed_.insert(id);
    CONSOLE.printf("  ! library: %s couldn't be moved to %s\n", from.c_str(), want.c_str());
    return true;
  }
  Disk n(*lib->disk(id));
  n.path.assign(dst);
  const Result r = lib->putDisk(n);
  if (!r.ok()) {
    renameFile(dst, from);
    placeFailed_.insert(id);
    CONSOLE.printf("  ! library: %s couldn't be moved: %s\n", from.c_str(), r.message.c_str());
    return true;
  }
  removeEmptyDirs(string(storepath::dirName(from)), storage::imagesDir(storepath::volumeOf(from)));
  if (const Disk *x = lib->disk(id)) checkMissing(*x);
  changed();
  CONSOLE.printf("library: %s -> %s\n", from.c_str(), dst.c_str());
  return true;
}

// Copies a file (VFS paths) of `size` bytes, reading the copy back: true when it matches.
bool copyVerified(const string &from, const string &to, long size) {
  constexpr uint32_t CHUNK = 32 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) return false;
  FILE *in = fopen(from.c_str(), "rb");
  FILE *out = in ? fopen(to.c_str(), "wb") : nullptr;
  uint32_t crc = 0;
  long done = 0;
  bool ok = in && out;
  while (ok && done < size) {
    const uint32_t n = std::min<uint32_t>(CHUNK, (uint32_t)(size - done));
    ok = fread(buf, 1, n, in) == n && fwrite(buf, 1, n, out) == n;
    crc = adffmt::crc32(buf, n, crc);
    done += n;
    taskYIELD();
  }
  if (out) {
    ok = fflush(out) == 0 && fsync(fileno(out)) == 0 && ok;
    ok = fclose(out) == 0 && ok;
  }
  if (in) fclose(in);
  if (ok) {
    uint32_t back = 0;
    long got = 0;
    FILE *f = fopen(to.c_str(), "rb");
    for (size_t n; f && (n = fread(buf, 1, CHUNK, f)) > 0; got += (long)n) back = adffmt::crc32(buf, n, back);
    if (f) fclose(f);
    ok = got == size && back == crc;
  }
  heap_caps_free(buf);
  return ok;
}

// A copy of a file disk: the file next to the images dir's others (the placement then moves it
// into its collection's folder), and a record with the same details. *newId: the copy.
bool copyDisk(const string &id, string *newId, string *err) {
  Disk orig;
  string src;
  {
    Lock l;
    const Disk *d = lib->disk(id);
    if (!d) {
      *err = "There's no disk " + id + ".";
      return false;
    }
    orig = *d;
    src = S(d->path);
  }
  if (!isFile(src)) {
    *err = "it has no file to copy.";
    return false;
  }
  if (media::fileInUse(src)) media::flushNow(30000);  // the Amiga's latest changes first
  const long size = sizeOf(src);
  if (size <= 0) {
    *err = onSd(src) && !sdcard::mounted() ? string(sdcard::notIn()) : "its file isn't there.";
    return false;
  }
  const storepath::Volume v = storepath::volumeOf(src);
  const string room = roomFor(v, (uint64_t)size);
  if (!room.empty()) {
    *err = room;
    return false;
  }
  const string dir = storage::imagesDir(v);
  mkdirs(dir);
  string dst;
  {
    Lock l;
    dst = storepath::uniquePath(storepath::join(dir, storepath::fileName(src)), [&](const string &p) {
      return lib->diskByPath(p) != nullptr || exists(p) || exists(p + ".part");
    });
  }
  if (dst.empty()) {
    *err = "no free file name was found for the copy.";
    return false;
  }
  bool ok;
  {
    FileLock fl;  // the Trashcan doesn't move the original meanwhile
    std::unique_ptr<sdcard::Busy> busy;
    if (v == storepath::Volume::Sd) {
      busy.reset(new sdcard::Busy);
      if (!*busy) {
        *err = sdcard::notIn();
        return false;
      }
    }
    const string part = media::fullPath(dst) + ".part";
    ok = copyVerified(media::fullPath(src), part, size);
    if (ok) ok = rename(part.c_str(), media::fullPath(dst).c_str()) == 0;
    if (!ok) unlink(part.c_str());
  }
  if (v == storepath::Volume::Sd) sdcard::noteWritten();
  if (!ok) {
    *err = v == storepath::Volume::Sd ? "writing to the SD card failed." : "writing to the drive's memory failed.";
    return false;
  }
  Lock l;
  Disk n(orig);
  n.id.clear();
  n.path.assign(dst);
  n.added.clear();
  n.updated.clear();
  n.label.clear();
  const Result r = lib->putDisk(n);
  if (!r.ok()) {
    deleteFile(dst);
    *err = r.message;
    return false;
  }
  if (const Disk *x = lib->disk(r.id)) checkMissing(*x);
  catLooked_[r.id] = S(n.crc32);
  changed();
  *newId = r.id;
  return true;
}

// A file disk that collections other than its home also hold (older libraries, disks.txt
// imports): one copy per call, never for the collection in the drive.
bool unshareOne() {
  string coll, disk;
  {
    Lock l;
    const string cur = media::currentSetId();
    for (const auto &p : lib->sharedFileDisks()) {
      if (p.first == cur || missing_.count(p.second) || unshareFailed_.count(p.first + "/" + p.second)) continue;
      const Disk *d = lib->disk(p.second);
      if (!d || (onSd(S(d->path)) && !sdcard::mounted())) continue;
      coll = p.first;
      disk = p.second;
      break;
    }
  }
  if (coll.empty()) return false;
  string nid, err;
  if (!copyDisk(disk, &nid, &err)) {
    Lock l;
    unshareFailed_.insert(coll + "/" + disk);
    CONSOLE.printf("  ! library: %s couldn't be copied for collection %s: %s\n", disk.c_str(), coll.c_str(), err.c_str());
    return true;
  }
  Lock l;
  const Collection *c = lib->collection(coll);
  if (!c || !holds(*c, disk) || media::currentSetId() == coll) {
    purge(Kind::Disk, nid);
    return true;
  }
  Collection n(*c);
  for (library::Str &x : n.disks)
    if (S(x) == disk) x.assign(nid);
  if (!lib->putCollection(n).ok()) {
    purge(Kind::Disk, nid);
    unshareFailed_.insert(coll + "/" + disk);
    return true;
  }
  changed();
  CONSOLE.printf("library: %s copied for %s (a disk's file belongs to one collection)\n", disk.c_str(), S(n.name).c_str());
  return true;
}

// ------------------------------------------------------------------ scan and import (storage task)
std::mutex scanMtx;  // guards scan_ (read by web tasks)
ScanState scan_;
std::atomic<bool> scanning_{false}, scanCancel_{false};
std::function<void(const ScanState &)> scanHook;
std::function<void(const char *, const string &)> noticeHook;
struct Pending {
  string path;
  uint32_t bytes;
};
std::vector<Pending> pend_;
size_t pendNext_ = 0;
std::vector<FoundFile> found_;
bool scanSd_ = false;
uint32_t lastProgress_ = 0;

void notice(const char *level, const string &text) {
  CONSOLE.printf("library: %s\n", text.c_str());
  if (noticeHook) noticeHook(level, text);
}

void progress(bool force) {
  if (!force && millis() - lastProgress_ < 250) return;
  lastProgress_ = millis();
  ScanState s;
  {
    std::lock_guard<std::mutex> g(scanMtx);
    s.id = scan_.id;
    s.state = scan_.state;
    s.done = scan_.done;
    s.total = scan_.total;
    s.current = scan_.current;
    s.message = scan_.message;
    s.started = scan_.started;
  }
  if (scanHook) scanHook(s);
}

// Reads one file: CRC32, volume name, DOS type, the catalogue's titles.
FoundFile readFound(const Pending &p) {
  FoundFile ff;
  ff.path = p.path;
  ff.bytes = p.bytes;
  ff.image = p.bytes == amfm::DD_IMAGE_BYTES || p.bytes == amfm::HD_IMAGE_BYTES;
  if (!ff.image) return ff;
  constexpr uint32_t CHUNK = 32 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  std::unique_ptr<sdcard::Busy> busy;
  if (onSd(p.path)) busy.reset(new sdcard::Busy);
  FILE *f = buf && (!busy || *busy) ? fopen(media::fullPath(p.path).c_str(), "rb") : nullptr;
  uint32_t crc = 0, got = 0;
  uint8_t boot[4] = {}, root[512] = {};
  const uint32_t rootAt = p.bytes / 2;
  for (size_t n; f && (n = fread(buf, 1, CHUNK, f)) > 0; got += n) {
    crc = adffmt::crc32(buf, n, crc);
    if (got == 0) memcpy(boot, buf, 4);
    if (rootAt >= got && rootAt + 512 <= got + n) memcpy(root, buf + (rootAt - got), 512);
    taskYIELD();
  }
  if (f) fclose(f);
  busy.reset();
  heap_caps_free(buf);
  ff.readable = f && got == p.bytes;
  if (!ff.readable) return ff;
  ff.crc32 = adffmt::crcHex(crc);
  struct Blocks {
    const uint8_t *root;
    uint32_t at;
  } bl{root, rootAt / 512};
  adfdir::ReadBlock rb = [](void *ctx, uint32_t n, uint8_t *out) {
    const Blocks *b = (const Blocks *)ctx;
    if (n != b->at) return false;
    memcpy(out, b->root, 512);
    return true;
  };
  string v;
  if (adfdir::volumeName(rb, &bl, p.bytes / 512, v)) ff.volume = adfdir::latin1ToUtf8(v);
  if (memcmp(boot, "DOS", 3) == 0) ff.dos = adfdir::dosTypeName(boot[3]);
  if (catalogue::present())
    for (const catalogue::Match &m : catalogue::lookup(crc, 8)) ff.catalogue.push_back({m.title.id, m.title.name, m.disk, m.of});
  return ff;
}

string stemOf(const string &path) {
  string s(storepath::fileName(path));
  if (s.size() > 4 && strcasecmp(s.c_str() + s.size() - 4, ".adf") == 0) s.resize(s.size() - 4);
  return s;
}

// Disk n of a file: the catalogue's (one title), else the name's; 99 when unknown.
int diskNumber(const FoundFile &f) {
  if (f.catalogue.size() == 1 && f.catalogue[0].disk) return f.catalogue[0].disk;
  const int n = library::parseDiskName(stemOf(f.path)).n;
  return n ? n : 99;
}

// "Disk 2" before "Disk 10", case aside.
bool naturalLess(const string &a, const string &b) {
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (isdigit((unsigned char)a[i]) && isdigit((unsigned char)b[j])) {
      size_t i2 = i, j2 = j;
      while (i2 < a.size() && isdigit((unsigned char)a[i2])) i2++;
      while (j2 < b.size() && isdigit((unsigned char)b[j2])) j2++;
      const unsigned long x = strtoul(a.substr(i, i2 - i).c_str(), nullptr, 10), y = strtoul(b.substr(j, j2 - j).c_str(), nullptr, 10);
      if (x != y) return x < y;
      i = i2;
      j = j2;
      continue;
    }
    const int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[j]);
    if (x != y) return x < y;
    i++;
    j++;
  }
  return a.size() - i < b.size() - j;
}

// A collection name nobody uses: "Lemmings", "Lemmings (2)", ... (under the lock).
string freeCollectionName(const string &raw) {
  string base = Library::cleanName(raw);
  if (base.empty()) base = "Collection";
  if (!lib->collectionByName(base)) return base;
  for (int k = 2; k < 1000; k++) {
    string b = base;
    const string suffix = " (" + std::to_string(k) + ")";
    while (b.size() + suffix.size() > 64 || (!b.empty() && ((unsigned char)b.back() & 0xC0) == 0x80)) b.pop_back();
    while (!b.empty() && ((unsigned char)b.back() & 0xC0) == 0xC0) b.pop_back();  // a cut character's lead byte
    const string n = Library::cleanName(b + suffix);
    if (!lib->collectionByName(n)) return n;
  }
  return base;
}

// A new disk for a found file (under the lock). "" when it couldn't be added (*why).
string addFound(const FoundFile &f, string *why) {
  const string stem = stemOf(f.path);
  const library::NameParts np = library::parseDiskName(stem);
  Disk d;
  const string name = Library::cleanName(stem);
  d.name.assign(name.empty() ? "Disk" : name);
  d.title.assign(f.catalogue.size() == 1 ? f.catalogue[0].name : np.base);
  d.publisher.assign(np.publisher);
  d.year = np.year;
  d.path.assign(f.path);
  d.bytes = f.bytes;
  d.hd = f.bytes == amfm::HD_IMAGE_BYTES;
  d.crc32.assign(f.crc32);
  d.volume.assign(f.volume);
  d.dos.assign(f.dos);
  if (f.catalogue.size() == 1) {
    d.catalogue.assign(f.catalogue[0].id);
    d.catalogueDisk = f.catalogue[0].disk ? f.catalogue[0].disk : 1;
    d.catalogueOf = f.catalogue[0].of;
  }
  Result r = lib->putDisk(d);
  if (!r.ok()) {  // the details from the name or catalogue didn't pass: the name and file are enough
    d.title.clear();
    d.publisher.clear();
    d.year = 0;
    d.catalogue.clear();
    r = lib->putDisk(d);
  }
  if (!r.ok()) {
    *why = r.message;
    return "";
  }
  catLooked_[r.id] = f.crc32;
  return r.id;
}

// Imports what the scan found (see library_store.h).
void applyImport(ScanReport &rep) {
  Lock l;
  failed_.clear();
  checkAllMissing();
  // Files that are a missing disk's, moved (by CRC32 and size).
  for (FoundFile &f : rep.found) {
    if (!f.image) {
      f.outcome = "not_image";
      continue;
    }
    if (!f.readable) {
      f.outcome = "unreadable";
      continue;
    }
    if (lib->diskByPath(f.path)) {
      f.outcome = "skipped";
      f.why = "It's in the library already.";
      continue;
    }
    for (const Disk *d : lib->disks()) {
      if (d->system || !missing_.count(S(d->id)) || S(d->crc32) != f.crc32 || d->bytes != f.bytes) continue;
      Disk n(*d);
      n.path.assign(f.path);
      if (lib->putDisk(n).ok()) {
        f.outcome = "relinked";
        f.diskId = S(d->id);
        missing_.erase(S(d->id));
        rep.relinked++;
      }
      break;
    }
  }
  // The rest: loose files become disks; each folder, a collection.
  const auto folders = lib->folders();
  std::map<string, string> byFolderLower;  // lower-case folder -> collection id (not in the Trashcan)
  for (const Collection *c : lib->collections()) {
    const auto it = folders.find(S(c->id));
    if (it == folders.end()) continue;
    string k = it->second;
    for (char &ch : k) ch = (char)tolower((unsigned char)ch);
    byFolderLower[k] = S(c->id);
  }
  struct Group {
    string folder;
    std::vector<FoundFile *> files;
  };
  std::map<string, Group> groups;  // lower-case folder (both volumes: the same collection)
  for (FoundFile &f : rep.found) {
    if (!f.outcome.empty()) continue;
    const string dir = storage::imagesDir(storepath::volumeOf(f.path)) + "/";
    const string rel = f.path.compare(0, dir.size(), dir) == 0 ? f.path.substr(dir.size()) : string(storepath::fileName(f.path));
    const size_t slash = rel.find('/');
    if (slash == string::npos) {
      string why;
      f.diskId = addFound(f, &why);
      f.outcome = f.diskId.empty() ? "skipped" : "added";
      f.why = why;
      rep.added += !f.diskId.empty();
      continue;
    }
    const string top = rel.substr(0, slash);
    string key = top;
    for (char &ch : key) ch = (char)tolower((unsigned char)ch);
    groups[key].folder = top;
    groups[key].files.push_back(&f);
  }
  for (auto &kv : groups) {
    Group &g = kv.second;
    std::stable_sort(g.files.begin(), g.files.end(), [](const FoundFile *a, const FoundFile *b) {
      const int x = diskNumber(*a), y = diskNumber(*b);
      return x != y ? x < y : naturalLess(string(storepath::fileName(a->path)), string(storepath::fileName(b->path)));
    });
    std::vector<string> ids;
    for (FoundFile *f : g.files) {
      string why;
      f->diskId = addFound(*f, &why);
      f->outcome = f->diskId.empty() ? "skipped" : "added";
      f->why = why;
      if (!f->diskId.empty()) {
        ids.push_back(f->diskId);
        rep.added++;
      }
    }
    if (ids.empty()) continue;
    Collection c;
    const auto it = byFolderLower.find(kv.first);
    const bool grow = it != byFolderLower.end() && lib->collection(it->second);
    if (grow) {
      c = *lib->collection(it->second);
    } else {
      c.name.assign(freeCollectionName(g.folder));
      // The catalogue's title when it agrees on every disk.
      string cat, catName;
      bool agree = true;
      for (const FoundFile *f : g.files) {
        if (f->catalogue.size() != 1 || (!cat.empty() && cat != f->catalogue[0].id)) agree = false;
        else if (cat.empty()) cat = f->catalogue[0].id, catName = f->catalogue[0].name;
      }
      if (agree && !cat.empty()) {
        c.title.assign(catName);
        c.catalogueId.assign(cat);
      }
    }
    std::vector<string> extra;
    for (const string &id : ids) {
      if (c.disks.size() < 10) c.disks.emplace_back(id);
      else extra.push_back(id);
    }
    const Result r = lib->putCollection(c);
    for (FoundFile *f : g.files) {
      if (f->diskId.empty()) continue;
      const bool in = std::find(extra.begin(), extra.end(), f->diskId) == extra.end();
      if (r.ok() && in) {
        f->collId = r.id;
        f->collName = S(c.name);
      } else {
        f->why = !r.ok() ? r.message : "The collection " + S(c.name) + " already holds 10 disks, so this one has none.";
      }
    }
    if (r.ok()) (grow ? rep.grewCollections : rep.madeCollections).push_back(S(c.name));
    if (r.ok() && !extra.empty())
      CONSOLE.printf("  ! library: %s holds 10 disks; %u more found in its folder stay without a collection\n",
                     S(c.name).c_str(), (unsigned)extra.size());
  }
  for (const Disk *d : lib->disks())
    if (missing_.count(S(d->id))) rep.missing.push_back(S(d->id));
  changed();
}

void startScan() {
  labels::requestScan();  // and pictures copied into labels/<folder>/ (label_store, after this)
  pend_.clear();
  pendNext_ = 0;
  found_.clear();
  scanCancel_ = false;
  std::vector<std::pair<string, uint32_t>> files;
  if (fsOk) walkImages("/images", 4, &files);
  scanSd_ = false;
  if (sdcard::mounted()) {
    sdcard::Busy b;
    if (b) {
      walkImages(sdcard::folder("images"), 4, &files);
      scanSd_ = true;
    }
  }
  {
    Lock l;
    for (const auto &f : files) {
      const string name(storepath::fileName(f.first));
      if (name.compare(0, 2, "._") == 0) continue;  // a Mac's resource-fork shadow, not an image
      if (!lib->diskByPath(f.first)) pend_.push_back({f.first, f.second});
    }
  }
  scanning_ = true;
  {
    std::lock_guard<std::mutex> g(scanMtx);
    scan_.id++;
    scan_.state = "running";
    scan_.done = 0;
    scan_.total = pend_.size();
    scan_.current.clear();
    scan_.started = isoNow();
    scan_.message = pend_.empty() ? "Looking for new disk images…" : "Reading " + std::to_string(pend_.size()) + " new file(s)…";
  }
  progress(true);
}

void finishScan() {
  ScanReport rep;
  rep.sd = scanSd_;
  rep.cancelled = scanCancel_;
  rep.found = std::move(found_);
  found_.clear();
  applyImport(rep);
  rep.finished = isoNow();
  auto list = [](const std::vector<string> &v) {
    string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? (i + 1 == v.size() ? " and " : ", ") : "") + v[i];
    return s;
  };
  string msg;
  if (rep.added) {
    msg = "Added " + std::to_string(rep.added) + (rep.added == 1 ? " disk" : " disks");
    if (!rep.madeCollections.empty())
      msg += ", and the collection" + string(rep.madeCollections.size() == 1 ? " " : "s ") + list(rep.madeCollections);
    if (!rep.grewCollections.empty()) msg += "; more disks for " + list(rep.grewCollections);
    msg += ".";
  }
  if (rep.relinked)
    msg += (msg.empty() ? "" : " ") + std::to_string(rep.relinked) + (rep.relinked == 1 ? " disk whose file had moved was" : " disks whose files had moved were") + " found again.";
  if (msg.empty()) msg = rep.cancelled ? "Stopped." : "No new disk images.";
  else if (rep.cancelled) msg = "Stopped. " + msg;
  if (!rep.missing.empty())
    msg += " " + std::to_string(rep.missing.size()) + (rep.missing.size() == 1 ? " disk is" : " disks are") + " missing.";
  const bool news = rep.added || rep.relinked;
  {
    std::lock_guard<std::mutex> g(scanMtx);
    scan_.state = rep.cancelled ? "cancelled" : "done";
    scan_.done = pendNext_;
    scan_.total = pend_.size();
    scan_.current.clear();
    scan_.message = msg;
    scan_.report = std::move(rep);
    scan_.hasReport = true;
  }
  pend_.clear();
  scanning_ = false;
  progress(true);
  if (news) notice("info", msg);
  else CONSOLE.printf("library: scan: %s\n", msg.c_str());
}

// One step of a scan, in the storage task's spare time: start, read one file, or finish.
bool importStep() {
  if (!scanning_) {
    if (!scanWanted.exchange(false)) return false;
    startScan();
    return true;
  }
  if (scanCancel_ || pendNext_ >= pend_.size()) {
    finishScan();
    return true;
  }
  if (media::storageQueued()) return true;  // a load or save first
  const Pending p = pend_[pendNext_];
  {
    std::lock_guard<std::mutex> g(scanMtx);
    scan_.done = pendNext_;
    scan_.current = string(storepath::fileName(p.path));
    scan_.message = "Reading " + scan_.current + "…";
  }
  progress(false);
  found_.push_back(readFound(p));
  pendNext_++;
  return true;
}
}  // namespace

uint32_t requestScan() {
  std::lock_guard<std::mutex> g(scanMtx);
  if (scanning_) return scan_.id;
  scanWanted = true;
  return scan_.id + 1;
}

void cancelScan() {
  if (scanning_) scanCancel_ = true;
}

ScanState scanState() {
  std::lock_guard<std::mutex> g(scanMtx);
  return scan_;
}

void onScanProgress(std::function<void(const ScanState &)> fn) { scanHook = std::move(fn); }
void onNotice(std::function<void(const char *, const string &)> fn) { noticeHook = std::move(fn); }

std::vector<string> seedTargets(const std::vector<string> &defaults) {
  Lock l;
  std::vector<string> out;
  for (const string &p : defaults) {
    string at = p;
    if (!lib->diskByPath(p)) {
      const string name(storepath::fileName(p));
      for (const Disk *d : lib->disks())
        if (!d->system && storepath::fileName(S(d->path)) == name) {
          at = S(d->path);
          break;
        }
    }
    out.push_back(at);
  }
  return out;
}

uint64_t trashBytes() {
  std::vector<string> files;
  {
    Lock l;
    for (const Disk *d : lib->disks(true)) files.push_back(trashPathOf(*d));
  }
  uint64_t n = 0;
  for (const string &f : files) n += std::max<long>(0, sizeOf(f));
  return n;
}

Result emptyTrash(EmptyReport *rep) {
  std::vector<string> disks, colls;
  {
    Lock l;
    for (const Disk *d : lib->disks(true)) disks.push_back(S(d->id));
    for (const Collection *c : lib->collections(true)) colls.push_back(S(c->id));
  }
  for (const string &id : colls) {
    Result r = purge(Kind::Collection, id);
    if (r.ok()) rep->collections++;
    else rep->problems.push_back(r.message);
  }
  for (const string &id : disks) {
    long size = -1;
    {
      Lock l;
      if (const Disk *d = lib->disk(id)) size = sizeOf(trashPathOf(*d));
    }
    Result r = purge(Kind::Disk, id);
    if (r.ok()) {
      rep->disks++;
      if (size > 0) rep->bytes += (uint64_t)size;
    } else {
      rep->problems.push_back(r.message);
    }
  }
  Result r;
  char b[120];
  snprintf(b, sizeof b, "Emptied the Trashcan: %d disk%s and %d collection%s, %lu KB freed.", rep->disks,
           rep->disks == 1 ? "" : "s", rep->collections, rep->collections == 1 ? "" : "s", (unsigned long)(rep->bytes / 1024));
  r.message = b;
  if (!rep->problems.empty()) r.err = Err::Storage;
  return r;
}

Result reorder(const std::vector<string> &ids) {
  Lock l;
  std::vector<const Collection *> all = lib->collections();
  std::vector<string> order;
  for (const string &id : ids) {
    const Collection *c = lib->collection(id);
    if (!c || !c->trashed.empty()) return Result::fail(Err::Invalid, "There's no collection " + id + ".");
    if (std::find(order.begin(), order.end(), id) == order.end()) order.push_back(id);
  }
  for (const Collection *c : all)
    if (std::find(order.begin(), order.end(), S(c->id)) == order.end()) order.push_back(S(c->id));
  Result r;
  for (size_t i = 0; i < order.size(); i++) {
    const Collection *c = lib->collection(order[i]);
    if (c->order == (int)i) continue;
    Collection n(*c);
    n.order = (int)i;
    r = lib->putCollection(n);
    if (!r.ok()) break;
  }
  changed();
  return r;
}

library::ImportReport importText(const string &text) {
  Lock l;
  library::ImportReport rep = lib->importDisksTxt(text.c_str());
  checkAllMissing();
  changed();
  return rep;
}

string exportText() {
  Lock l;
  return lib->exportDisksTxt();
}

bool insertCollection(const string &id, int disk, string *err) {
  string name;
  {
    Lock l;
    const Collection *c = lib->collection(id);
    if (!c || !c->trashed.empty()) {
      *err = c ? S(c->name) + " is in the Trashcan. Restore it first." : "There's no collection " + id + ".";
      return false;
    }
    name = S(c->name);
  }
  return media::insert(name, disk, err);
}

bool insertDisk(const string &id, string *err) {
  diskset::DiskRef ref;
  string name;
  {
    Lock l;
    const Disk *d = lib->disk(id);
    if (!d || !d->trashed.empty()) {
      *err = d ? S(d->name) + " is in the Trashcan. Restore it first." : "There's no disk " + id + ".";
      return false;
    }
    ref.path = S(d->path);
    ref.readOnly = d->readOnly || d->system;
    name = S(d->name);
  }
  return media::insertQuick(name, ref, err);
}

void reload() {
  Lock l;
  failed_.clear();
  stale_.clear();
  load();
  changed();
}

bool compact(string *msg) { return compactNow(msg); }

int rescan() { return (int)requestScan(); }

void addFile(const string &path) {
  Lock l;
  if (lib->diskByPath(path)) return;
  Disk d;
  const size_t slash = path.rfind('/');
  string name = path.substr(slash == string::npos ? 0 : slash + 1);
  if (name.size() > 4 && strcasecmp(name.c_str() + name.size() - 4, ".adf") == 0) name.resize(name.size() - 4);
  name = Library::cleanName(name);
  d.name.assign(name.empty() ? "Disk" : name);
  d.path.assign(path);
  const Result r = lib->putDisk(d);
  if (r.ok()) {
    CONSOLE.printf("  added to the library as %s (no collection yet)\n", r.id.c_str());
    if (const Disk *n = lib->disk(r.id)) checkMissing(*n);
    changed();
  } else {
    CONSOLE.printf("  ! not added to the library: %s\n", r.message.c_str());
  }
}

void filesChanged(const std::vector<string> &paths) {
  Lock l;
  for (const string &p : paths) {
    if (const Disk *d = lib->diskByPath(p)) {
      stale_.insert(S(d->id));
      failed_.erase(S(d->id));
      checkMissing(*d);
    } else if (exists(p)) {
      addFile(p);
    }
  }
}

Stats stats() {
  Stats s{};
  {
    Lock l;
    s.disks = lib->diskCount();
    s.collections = lib->collectionCount();
    s.tags = lib->tagCount();
    s.trashDisks = lib->diskCount(true);
    s.trashCollections = lib->collectionCount(true);
    s.journalBytes = lib->journalBytes();
    s.liveBytes = lib->liveBytes();
    s.journalLines = journalLines;
    s.skippedLines = skippedLines;
    s.compactions = compactions;
    s.lastCompaction = lastCompaction;
    s.problem = problem;
    s.saved = problem.empty();
    for (const Disk *d : lib->disks())
      if ((d->sha1.empty() || stale_.count(S(d->id))) && !failed_.count(S(d->id)) && !missing_.count(S(d->id))) s.pendingChecks++;
  }
  return s;
}

void service() {
  static uint32_t last = 0;
  if (millis() - last < 500) return;
  last = millis();
  const string id = media::currentSetId();
  if (id.empty() || id == "quick" || id == lastSeen) return;
  lastSeen = id;
  if (id != lastStored) {  // kept whatever drive.startup says, so switching to "last" works at once
    saveLast(id);  // here, not queued: ~2 ms, and a power cut can't lose it while the storage task is busy
    lastStored = id;
  }
  queueTouch(false, id);
}

void savePending() {
  while (saveTouch()) {
  }
}

// ------------------------------------------------------------------ maintenance
void freeze(const string &why) {
  {
    Lock l;
    if (!frozen) lockedBefore = lib->lockedWhy();
    lib->lock(why);
    frozen = true;
  }
  xSemaphoreTake(idleMtx, portMAX_DELAY);  // the spare-time step in progress has finished
  xSemaphoreGive(idleMtx);
}

void thaw() {
  Lock l;
  if (!frozen) return;
  lib->lock(lockedBefore);
  lockedBefore.clear();
  frozen = false;
}

bool isFrozen() { return frozen; }

size_t snapshot(string *text) {
  Lock l;
  text->clear();
  return lib->compact([&](const string &line) {
    *text += line;
    *text += '\n';
  });
}

string fileOf(const Disk &d) {
  if (d.system) return "";
  return d.trashed.empty() ? S(d.path) : trashPathOf(d);
}

std::pmr::memory_resource *psram() {
  static PsramResource r;
  return &r;
}

const char *journalPath() { return JOURNAL; }

string startupCollection() {
  const string mode = settings::registry().get("drive.startup");
  if (mode == "none") return "";
  const diskset::ParseResult sets = media::setsCopy();
  // Every disk's file is there (a collection on the SD card isn't while the card is out). The
  // card is mounted before media starts, so the missing flags are current.
  auto present = [](const diskset::SetDef &s) {
    Lock l;
    const Collection *c = lib->collection(s.id);
    if (!c) return true;
    for (const library::Str &id : c->disks) {
      const Disk *d = lib->disk(id);
      if (!d || missing_.count(S(id))) return false;
    }
    return true;
  };
  auto skipped = [](const diskset::SetDef &s) {
    CONSOLE.printf("drive.startup: %s skipped: not all of its disks are there (is the SD card in?)\n", s.name.c_str());
  };
  if (mode == "last" && !lastStored.empty())
    for (const diskset::SetDef &s : sets.sets)
      if (s.id == lastStored && s.blocked.empty()) {
        if (present(s)) return s.name;
        skipped(s);
      }
  for (const diskset::SetDef &s : sets.sets) {
    if (!s.blocked.empty() || (mode == "last" && s.id == lastStored)) continue;
    if (present(s)) return s.name;
    skipped(s);
  }
  return "";
}

}  // namespace libstore
