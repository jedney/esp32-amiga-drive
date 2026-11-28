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
#include <set>

#include "AdfDir.h"
#include "AdfFormat.h"
#include "AmigaMfm.h"
#include "DiskName.h"
#include "StoragePaths.h"
#include "app.h"
#include "catalogue.h"
#include "console.h"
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

void idleWork() {
  bool doCompact;
  {
    Lock l;
    doCompact = lib->shouldCompact() && !problem.size() && lib->lockedWhy().empty();
  }
  if (doCompact) {
    compactNow(nullptr);
    return;
  }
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
    out.printf("  %d image file(s) added as disks without a collection\n", rescan());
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
       "library counts and journal size; rewrite the journal; print it as disks.txt; add image files in /images it lacks",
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
  });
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

Result putCollection(const Collection &c) {
  Lock l;
  Result r = lib->putCollection(c);
  if (r.ok()) changed();
  return r;
}

Result putTag(const library::Tag &t) {
  Lock l;
  Result r = lib->putTag(t);
  if (r.ok()) changed();
  return r;
}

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
  string file;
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
  if (isFile(file) && exists(file)) {
    FileLock fl;
    if (!deleteFile(file)) CONSOLE.printf("  ! library: %s couldn't be deleted\n", file.c_str());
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
  const string dir = storage::imagesDir(to);
  mkdirs(dir);
  string dst;
  {
    Lock l;
    dst = storepath::uniquePath(storepath::join(dir, storepath::fileName(src)),
                                [&](const string &p) { return lib->diskByPath(p) != nullptr || exists(p) || exists(p + ".part"); });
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
  const string dir = storage::imagesDir(img.volume);
  mkdirs(dir);
  string dst;
  {
    Lock l;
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

ScanReport scanStorage(const std::function<bool(size_t, size_t, const string &)> &progress) {
  ScanReport rep;
  std::vector<std::pair<string, uint32_t>> files;
  if (fsOk) walkImages("/images", 4, &files);
  if (sdcard::mounted()) {
    sdcard::Busy b;
    if (b) {
      walkImages(sdcard::folder("images"), 4, &files);
      rep.sd = true;
    }
  }
  {
    Lock l;
    std::vector<std::pair<string, uint32_t>> fresh;
    for (auto &f : files)
      if (!lib->diskByPath(f.first)) fresh.push_back(f);
    files.swap(fresh);
  }
  constexpr uint32_t CHUNK = 32 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  for (size_t i = 0; i < files.size(); i++) {
    if (!progress(i, files.size(), files[i].first)) {
      rep.cancelled = true;
      break;
    }
    FoundFile ff;
    ff.path = files[i].first;
    ff.bytes = files[i].second;
    ff.image = ff.bytes == amfm::DD_IMAGE_BYTES || ff.bytes == amfm::HD_IMAGE_BYTES;
    if (ff.image && buf) {
      std::unique_ptr<sdcard::Busy> busy;
      if (onSd(ff.path)) busy.reset(new sdcard::Busy);
      FILE *f = (!busy || *busy) ? fopen(media::fullPath(ff.path).c_str(), "rb") : nullptr;
      uint32_t crc = 0, got = 0;
      uint8_t boot[4] = {}, root[512] = {};
      const uint32_t rootAt = ff.bytes / 2;
      for (size_t n; f && (n = fread(buf, 1, CHUNK, f)) > 0; got += n) {
        crc = adffmt::crc32(buf, n, crc);
        if (got == 0) memcpy(boot, buf, 4);
        if (rootAt >= got && rootAt + 512 <= got + n) memcpy(root, buf + (rootAt - got), 512);
        taskYIELD();
      }
      if (f) fclose(f);
      ff.readable = f && got == ff.bytes;
      if (ff.readable) {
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
        if (adfdir::volumeName(rb, &bl, ff.bytes / 512, v)) ff.volume = adfdir::latin1ToUtf8(v);
        if (memcmp(boot, "DOS", 3) == 0) ff.dos = adfdir::dosTypeName(boot[3]);
        Lock l;
        for (const Disk *d : lib->disks())
          if (S(d->crc32) == ff.crc32 && d->bytes == ff.bytes) {
            ff.sameAs = S(d->id);
            ff.sameAsName = S(d->name);
            break;
          }
      }
    }
    rep.found.push_back(std::move(ff));
  }
  heap_caps_free(buf);
  Lock l;
  failed_.clear();
  checkAllMissing();
  for (const Disk *d : lib->disks())
    if (missing_.count(S(d->id))) rep.missing.push_back(S(d->id));
  rev_++;
  return rep;
}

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

int rescan() {
  Lock l;
  const int n = fsOk ? addLooseImages() : 0;
  failed_.clear();
  checkAllMissing();
  changed();
  return n;
}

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
    saveLast(id);
    lastStored = id;
  }
  Lock l;
  if (lib->touchInserted(id).ok()) rev_++;
}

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
