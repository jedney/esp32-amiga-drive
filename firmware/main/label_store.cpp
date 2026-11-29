// label_store.cpp - see label_store.h.
#include "label_store.h"

#include <dirent.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "AdfFormat.h"
#include "app.h"
#include "library_store.h"
#include "media.h"
#include "sdcard.h"
#include "storage.h"
#include "web_ws.h"

namespace labels {

namespace {

using library::Err;
using library::Result;
using std::string;
using storepath::Volume;

std::mutex mtx;  // the labels lock: every change to a label's files
std::mutex vm;   // guards versions, candidates, unmatched_ (held briefly, never with file I/O)
std::map<string, uint32_t> versions;   // collection id -> changes since boot (part of the ETag)
std::map<string, string> candidates;   // collection id -> its generated candidate's path
std::vector<string> unmatched_;
std::set<string> placeFailed;           // collections whose label couldn't be moved (until the library changes)
uint32_t placeRev = 0;
std::atomic<bool> scanWanted{false};
uint32_t nonce() {
  static const uint32_t n = esp_random();  // a new ETag every boot: the version counters start again
  return n;
}

string S(const library::Str &s) { return string(s.data(), s.size()); }
bool onSd(const string &p) { return storepath::volumeOf(p) == Volume::Sd; }
string vfs(const string &p) { return media::fullPath(p); }
bool fileThere(const string &p) {
  struct stat st;
  return !p.empty() && stat(vfs(p).c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
}
bool dirThere(const string &p) {
  struct stat st;
  return stat(vfs(p).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
void bump(const string &id) {
  std::lock_guard<std::mutex> g(vm);
  versions[id]++;
}
// The card held for a whole operation on it (nothing for internal paths).
struct CardHold {
  std::unique_ptr<sdcard::Busy> b;
  bool ok = true;
  explicit CardHold(bool sd) {
    if (!sd) return;
    b.reset(new sdcard::Busy);
    ok = (bool)*b;
  }
};

Result fail(Err e, const string &m) { return Result::fail(e, m); }

// The collection's label path and folder name (library lock taken briefly).
struct Coll {
  bool found = false, trashed = false;
  string name, label, folder;
};
Coll collOf(const string &id) {
  Coll c;
  libstore::read([&](const library::Library &lib) {
    const library::Collection *x = lib.collection(id);
    if (!x) return;
    c.found = true;
    c.trashed = !x->trashed.empty();
    c.name = S(x->name);
    c.label = S(x->label);
    const auto f = lib.folders();
    const auto it = f.find(id);
    c.folder = it == f.end() ? id : it->second;
  });
  return c;
}

// Removes dir and its parents up to (not including) stop while they're empty. The card held by
// the caller for SD paths.
void removeEmptyDirs(string dir, const string &stop) {
  while (dir.size() > stop.size() && dir.compare(0, stop.size() + 1, stop + "/") == 0) {
    if (rmdir(vfs(dir).c_str()) != 0) return;
    dir = string(storepath::dirName(dir));
  }
}
void tidy(const string &path) {
  if (path.empty()) return;
  removeEmptyDirs(string(storepath::dirName(path)), storage::labelsDir(storepath::volumeOf(path)));
}

void unlinkIf(const string &p) {
  if (!p.empty()) unlink(vfs(p).c_str());
}

// Renames a file over `to` (FAT can't rename onto an existing file: it goes first).
bool replaceWith(const string &from, const string &to) {
  if (onSd(to)) unlink(vfs(to).c_str());
  return rename(vfs(from).c_str(), vfs(to).c_str()) == 0;
}

// Writes n bytes (the first `head` from `first`, the rest from `read`) to path.part, fsyncs and
// renames it over path. The card held by the caller.
bool writeFile(const string &path, const uint8_t *first, size_t head, size_t n, const Reader &read, string *why) {
  const string part = vfs(path) + ".part";
  FILE *f = fopen(part.c_str(), "wb");
  if (!f) {
    *why = "The picture's file couldn't be created.";
    return false;
  }
  constexpr size_t CHUNK = 16 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  bool ok = buf != nullptr;
  if (!ok) *why = "The drive is short of memory. Try again in a moment.";
  size_t done = 0;
  if (ok && head) {
    ok = fwrite(first, 1, head, f) == head;
    done = head;
  }
  while (ok && done < n) {
    const int k = read(buf, std::min(CHUNK, n - done));
    if (k <= 0) {
      ok = false;
      *why = "The picture stopped arriving before all of it was there. Try again.";
      break;
    }
    ok = fwrite(buf, 1, (size_t)k, f) == (size_t)k;
    done += (size_t)k;
  }
  if (ok && done != n) ok = false;
  heap_caps_free(buf);
  if (ok && (fflush(f) != 0 || fsync(fileno(f)) != 0)) ok = false;
  if (fclose(f) != 0) ok = false;
  if (ok) ok = replaceWith(path + ".part", path);
  if (!ok) {
    unlink(part.c_str());
    if (why->empty()) *why = onSd(path) ? "Writing to the SD card failed." : "Writing to the drive's memory failed.";
  }
  if (onSd(path)) sdcard::noteWritten();
  return ok;
}

// Copies a file to another path (VFS paths), reading the copy back: true when it matches.
bool copyChecked(const string &from, const string &to) {
  constexpr size_t CHUNK = 32 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) return false;
  FILE *in = fopen(from.c_str(), "rb");
  FILE *out = in ? fopen(to.c_str(), "wb") : nullptr;
  bool ok = in && out;
  uint32_t crc = 0;
  size_t total = 0;
  for (size_t k; ok && (k = fread(buf, 1, CHUNK, in)) > 0; total += k) {
    ok = fwrite(buf, 1, k, out) == k;
    crc = adffmt::crc32(buf, k, crc);
  }
  if (out) {
    ok = fflush(out) == 0 && fsync(fileno(out)) == 0 && ok;
    ok = fclose(out) == 0 && ok;
  }
  if (in) fclose(in);
  if (ok) {
    uint32_t back = 0;
    size_t got = 0;
    FILE *f = fopen(to.c_str(), "rb");
    for (size_t k; f && (k = fread(buf, 1, CHUNK, f)) > 0; got += k) back = adffmt::crc32(buf, k, back);
    if (f) fclose(f);
    ok = got == total && back == crc;
  }
  heap_caps_free(buf);
  if (!ok) unlink(to.c_str());
  return ok;
}

string candidateOf(const string &id) {
  std::lock_guard<std::mutex> g(vm);
  const auto it = candidates.find(id);
  return it == candidates.end() ? "" : it->second;
}

// The volume a new picture for this collection goes to: its label's, else storage.labels.
Volume volumeFor(const Coll &c, string *err) {
  if (!c.label.empty()) {
    const Volume v = storepath::volumeOf(c.label);
    if (v == Volume::Sd && !sdcard::mounted()) {
      *err = string(sdcard::notIn()) + " The label is on it.";
      return Volume::None;
    }
    return v;
  }
  return storage::targetFor(storage::Kind::Labels, err);
}

// ---- the storage task's spare time

// Pictures copied into labels/<folder>/ on a PC, for collections without a label.
void importScan() {
  struct Want {
    string id, name, folder;
    bool done = false;
  };
  std::vector<Want> want;
  std::set<string> folders;  // lower case
  libstore::read([&](const library::Library &lib) {
    const auto f = lib.folders();
    for (const auto &kv : f) {
      string low = kv.second;
      for (char &ch : low) ch = (char)tolower((unsigned char)ch);
      folders.insert(low);
    }
    for (const library::Collection *c : lib.collections())
      if (c->label.empty()) {
        const auto it = f.find(S(c->id));
        if (it != f.end()) want.push_back({S(c->id), S(c->name), it->second});
      }
  });
  std::vector<string> stray;
  for (Volume v : {Volume::Internal, Volume::Sd}) {
    if (v == Volume::Sd && !sdcard::mounted()) continue;
    CardHold hold(v == Volume::Sd);
    if (!hold.ok) continue;
    const string dir = storage::labelsDir(v);
    for (Want &w : want) {
      if (w.done) continue;
      const string sub = storepath::join(dir, w.folder);
      DIR *d = opendir(vfs(sub).c_str());
      if (!d) continue;
      std::vector<string> pics;
      while (struct dirent *e = readdir(d))
        if (storepath::labelCandidateName(e->d_name)) pics.push_back(e->d_name);
      closedir(d);
      pics.erase(std::remove_if(pics.begin(), pics.end(), [&](const string &n) { return !fileThere(storepath::join(sub, n)); }),
                 pics.end());
      if (pics.empty()) continue;
      std::sort(pics.begin(), pics.end());
      const string from = storepath::join(sub, pics[0]);
      const string to = storepath::labelFile(dir, w.folder, storepath::pictureExt(pics[0]));
      if (from != to && !(v == Volume::Sd && library::iequals(from, to)) && rename(vfs(from).c_str(), vfs(to).c_str()) != 0) {
        CONSOLE.printf("  ! labels: %s couldn't be renamed to %s\n", from.c_str(), to.c_str());
        continue;
      }
      const string got = (from != to && !(v == Volume::Sd && library::iequals(from, to))) ? to : from;
      const Result r = libstore::setLabel(w.id, got);
      if (!r.ok()) {
        CONSOLE.printf("  ! labels: %s: %s\n", got.c_str(), r.message.c_str());
        continue;
      }
      w.done = true;
      bump(w.id);
      CONSOLE.printf("labels: %s is now %s's label\n", got.c_str(), w.name.c_str());
      webws::toast("info", "Found a label picture for " + w.name + ".");
    }
    // Folders of pictures no collection has: reported, not imported.
    DIR *d = opendir(vfs(dir).c_str());
    if (!d) continue;
    std::vector<string> subs;
    while (struct dirent *e = readdir(d)) {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
      string low = e->d_name;
      for (char &ch : low) ch = (char)tolower((unsigned char)ch);
      if (!folders.count(low)) subs.push_back(e->d_name);
    }
    closedir(d);
    subs.erase(std::remove_if(subs.begin(), subs.end(), [&](const string &n) { return !dirThere(storepath::join(dir, n)); }),
               subs.end());
    for (const string &s : subs) {
      const string sub = storepath::join(dir, s);
      DIR *sd = opendir(vfs(sub).c_str());
      if (!sd) continue;
      bool pic = false;
      while (struct dirent *e = readdir(sd)) pic |= storepath::labelCandidateName(e->d_name);
      closedir(sd);
      if (pic) {
        stray.push_back(sub);
        CONSOLE.printf("labels: the pictures in %s belong to no collection (not used)\n", sub.c_str());
      }
    }
  }
  std::lock_guard<std::mutex> g(vm);
  unmatched_ = stray;
}

// One label to the folder its collection's name now gives it (after a rename or a restore).
bool placeOne() {
  const uint32_t rev = libstore::rev();
  if (rev != placeRev) {
    placeFailed.clear();
    placeRev = rev;
  }
  string id, from, to;
  libstore::read([&](const library::Library &lib) {
    const auto folders = lib.folders();
    for (const library::Collection *c : lib.collections()) {
      const string label = S(c->label), cid = S(c->id);
      if (label.empty() || placeFailed.count(cid)) continue;
      const Volume v = storepath::volumeOf(label);
      if (v == Volume::Sd && !sdcard::mounted()) continue;
      const string want = lib.labelPlaceFor(*c, storage::labelsDir(v), folders);
      // FAT doesn't tell case apart: "LEMMINGS/LEMMINGS-label.jpg" is Lemmings' already.
      if (want.empty() || want == label || (v == Volume::Sd && library::iequals(want, label))) continue;
      id = cid;
      from = label;
      to = want;
      return;
    }
  });
  if (id.empty()) return false;
  CardHold hold(onSd(from));
  bool ok = hold.ok && fileThere(from) && !fileThere(to);
  if (ok) {
    storage::makeDirs(string(storepath::dirName(to)));
    ok = rename(vfs(from).c_str(), vfs(to).c_str()) == 0;
  }
  if (ok) {
    const string th = storepath::labelSibling(from, "thumb"), cand = candidateOf(id);
    if (fileThere(th)) rename(vfs(th).c_str(), vfs(storepath::labelSibling(to, "thumb")).c_str());
    if (!cand.empty() && fileThere(cand)) {
      const string nc = storepath::labelSibling(to, "new");
      if (rename(vfs(cand).c_str(), vfs(nc).c_str()) == 0) {
        std::lock_guard<std::mutex> g(vm);
        candidates[id] = nc;
      }
    }
    const Result r = libstore::setLabel(id, to);
    if (!r.ok()) {
      rename(vfs(to).c_str(), vfs(from).c_str());
      ok = false;
    }
  }
  if (onSd(from)) sdcard::noteWritten();
  if (!ok) {
    placeFailed.insert(id);
    CONSOLE.printf("  ! labels: %s couldn't be moved to %s\n", from.c_str(), to.c_str());
    return true;
  }
  tidy(from);
  bump(id);
  CONSOLE.printf("labels: %s -> %s\n", from.c_str(), to.c_str());
  return true;
}

}  // namespace

// ------------------------------------------------------------------ reads

std::string etagOf(const library::Collection &c) {
  if (c.label.empty()) return "";
  const string key = S(c.label) + "|" + S(c.updated);
  uint32_t v = 0;
  {
    std::lock_guard<std::mutex> g(vm);
    const auto it = versions.find(S(c.id));
    if (it != versions.end()) v = it->second;
  }
  char b[40];
  snprintf(b, sizeof b, "%08lx-%lx-%lx", (unsigned long)adffmt::crc32(key.data(), key.size()), (unsigned long)nonce(),
           (unsigned long)v);
  return b;
}

Info info(const string &collId) {
  Info i;
  libstore::read([&](const library::Library &lib) {
    const library::Collection *c = lib.collection(collId);
    if (!c) return;
    i.found = true;
    i.name = S(c->name);
    i.label = S(c->label);
    i.etag = etagOf(*c);
  });
  if (!i.label.empty()) i.thumb = storepath::labelSibling(i.label, "thumb");
  i.candidate = candidateOf(collId);
  return i;
}

const char *mimeOf(const string &path) {
  const string e = storepath::pictureExt(storepath::fileName(path));
  if (e == ".png") return "image/png";
  if (e == ".webp") return "image/webp";
  return "image/jpeg";
}

std::string sniff(const uint8_t *p, size_t n) {
  if (n >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return ".jpg";
  if (n >= 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return ".png";
  if (n >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4)) return ".webp";
  return "";
}

std::vector<std::string> unmatched() {
  std::lock_guard<std::mutex> g(vm);
  return unmatched_;
}

// ------------------------------------------------------------------ writes

Result save(const string &collId, bool thumb, const string &ext, const uint8_t *first, size_t head, size_t n,
            const Reader &read) {
  std::lock_guard<std::mutex> l(mtx);
  const Coll c = collOf(collId);
  if (!c.found) return fail(Err::NotFound, "There's no collection " + collId + ".");
  if (c.trashed) return fail(Err::Conflict, c.name + " is in the Trashcan. Restore it first.");
  string target, err;
  Volume v;
  if (thumb) {
    if (c.label.empty()) return fail(Err::Conflict, c.name + " has no label yet, so it can't have a thumbnail.");
    target = storepath::labelSibling(c.label, "thumb");
    v = storepath::volumeOf(target);
    if (v == Volume::Sd && !sdcard::mounted()) return fail(Err::Storage, string(sdcard::notIn()) + " The label is on it.");
  } else {
    v = volumeFor(c, &err);
    if (v == Volume::None) return fail(Err::Storage, err);
    target = storepath::labelFile(storage::labelsDir(v), c.folder, ext);
  }
  const string room = libstore::roomFor(v, n);
  if (!room.empty()) return fail(Err::Storage, room);
  CardHold hold(v == Volume::Sd);
  if (!hold.ok) return fail(Err::Storage, sdcard::notIn());
  storage::makeDirs(string(storepath::dirName(target)));
  string why;
  if (!writeFile(target, first, head, n, read, &why)) return fail(Err::Storage, why);
  if (!thumb) {
    const string oldThumb = c.label.empty() ? "" : storepath::labelSibling(c.label, "thumb");
    if (!c.label.empty() && c.label != target) unlinkIf(c.label);
    unlinkIf(oldThumb);  // the page makes a new one
    const Result r = libstore::setLabel(collId, target);
    if (!r.ok()) {
      unlinkIf(target);
      return r;
    }
    if (!c.label.empty() && c.label != target) tidy(c.label);
    if (onSd(target)) sdcard::noteWritten();
  }
  bump(collId);
  CONSOLE.printf("labels: %s's %s saved (%u bytes, %s)\n", c.name.c_str(), thumb ? "thumbnail" : "label", (unsigned)n,
                 target.c_str());
  Result r;
  r.id = target;
  return r;
}

Result saveCandidate(const string &collId, const uint8_t *data, size_t n, string *path) {
  std::lock_guard<std::mutex> l(mtx);
  const Coll c = collOf(collId);
  if (!c.found || c.trashed) return fail(Err::NotFound, "The collection is gone, so its label wasn't kept.");
  string err;
  const Volume v = volumeFor(c, &err);
  if (v == Volume::None) return fail(Err::Storage, err);
  const string p = storepath::labelSibling(storepath::labelFile(storage::labelsDir(v), c.folder, ".jpg"), "new");
  const string old = candidateOf(collId);
  const string room = libstore::roomFor(v, n);
  if (!room.empty()) return fail(Err::Storage, room);
  CardHold hold(v == Volume::Sd);
  if (!hold.ok) return fail(Err::Storage, sdcard::notIn());
  storage::makeDirs(string(storepath::dirName(p)));
  string why;
  if (!writeFile(p, data, n, n, nullptr, &why)) return fail(Err::Storage, why);
  if (!old.empty() && old != p && !(onSd(old) && !sdcard::mounted())) {
    CardHold h2(onSd(old));
    if (h2.ok) unlinkIf(old);
  }
  {
    std::lock_guard<std::mutex> g(vm);
    candidates[collId] = p;
  }
  *path = p;
  return {};
}

Result accept(const string &collId) {
  std::lock_guard<std::mutex> l(mtx);
  const Coll c = collOf(collId);
  if (!c.found) return fail(Err::NotFound, "There's no collection " + collId + ".");
  if (c.trashed) return fail(Err::Conflict, c.name + " is in the Trashcan. Restore it first.");
  const string cand = candidateOf(collId);
  if (cand.empty()) return fail(Err::NotFound, "There's no new label waiting for " + c.name + ".");
  CardHold hold(onSd(cand) || onSd(c.label));
  if (!hold.ok) return fail(Err::Storage, sdcard::notIn());
  if (!fileThere(cand)) return fail(Err::NotFound, "The new label's file isn't there any more. Make it again.");
  const string target = storepath::labelFile(storage::labelsDir(storepath::volumeOf(cand)), c.folder, ".jpg");
  if (!c.label.empty()) {
    unlinkIf(storepath::labelSibling(c.label, "thumb"));
    if (c.label != target) unlinkIf(c.label);
  }
  if (!replaceWith(cand, target)) return fail(Err::Storage, "The new label couldn't be saved.");
  if (onSd(target)) sdcard::noteWritten();
  const Result r = libstore::setLabel(collId, target);
  if (!r.ok()) return r;
  if (!c.label.empty() && c.label != target) tidy(c.label);
  {
    std::lock_guard<std::mutex> g(vm);
    candidates.erase(collId);
  }
  bump(collId);
  CONSOLE.printf("labels: %s's new label is %s\n", c.name.c_str(), target.c_str());
  Result ok;
  ok.id = target;
  return ok;
}

Result discard(const string &collId) {
  std::lock_guard<std::mutex> l(mtx);
  const string cand = candidateOf(collId);
  if (cand.empty()) return fail(Err::NotFound, "There's no new label waiting.");
  CardHold hold(onSd(cand));
  if (!hold.ok) return fail(Err::Storage, sdcard::notIn());
  unlinkIf(cand);
  tidy(cand);
  std::lock_guard<std::mutex> g(vm);
  candidates.erase(collId);
  return {};
}

Result remove(const string &collId) {
  std::lock_guard<std::mutex> l(mtx);
  const Coll c = collOf(collId);
  if (!c.found) return fail(Err::NotFound, "There's no collection " + collId + ".");
  const string cand = candidateOf(collId);
  if (c.label.empty() && cand.empty()) return fail(Err::NotFound, c.name + " has no label.");
  CardHold hold(onSd(c.label) || onSd(cand));
  if (!hold.ok) return fail(Err::Storage, string(sdcard::notIn()) + " The label is on it.");
  if (!c.label.empty()) {
    const Result r = libstore::setLabel(collId, "");
    if (!r.ok()) return r;
    unlinkIf(c.label);
    unlinkIf(storepath::labelSibling(c.label, "thumb"));
  }
  unlinkIf(cand);
  tidy(c.label.empty() ? cand : c.label);
  if (onSd(c.label) || onSd(cand)) sdcard::noteWritten();
  {
    std::lock_guard<std::mutex> g(vm);
    candidates.erase(collId);
  }
  bump(collId);
  return {};
}

void deleteFiles(const string &labelPath) {
  if (labelPath.empty()) return;
  CardHold hold(onSd(labelPath));
  if (!hold.ok) {
    CONSOLE.printf("  ! labels: %s stays (the SD card isn't in)\n", labelPath.c_str());
    return;
  }
  unlinkIf(labelPath);
  unlinkIf(storepath::labelSibling(labelPath, "thumb"));
  unlinkIf(storepath::labelSibling(labelPath, "new"));
  tidy(labelPath);
  if (onSd(labelPath)) sdcard::noteWritten();
}

// ------------------------------------------------------------------ moves

Result checkMove(const string &collId, Volume to, string *name, string *fromVolume) {
  const Coll c = collOf(collId);
  if (name) *name = c.name;
  if (!c.found) return fail(Err::NotFound, "There's no collection " + collId + ".");
  if (fromVolume) *fromVolume = storepath::volumeName(storepath::volumeOf(c.label));
  if (c.label.empty()) return fail(Err::NotFound, c.name + " has no label.");
  if (c.trashed) return fail(Err::Conflict, c.name + " is in the Trashcan. Put it back first.");
  if (to != Volume::Internal && to != Volume::Sd)
    return fail(Err::Invalid, "A label can move to the SD card (sd) or the drive's memory (internal).");
  if (storepath::volumeOf(c.label) == to)
    return fail(Err::Conflict, c.name + (to == Volume::Sd ? "'s label is already on the SD card." : "'s label is already in the drive's memory."));
  if ((to == Volume::Sd || onSd(c.label)) && !sdcard::mounted()) return fail(Err::Storage, sdcard::notIn());
  return {};
}

Result move(const string &collId, Volume to, string *newPath) {
  std::lock_guard<std::mutex> l(mtx);
  Result chk = checkMove(collId, to);
  if (!chk.ok()) return chk;
  const Coll c = collOf(collId);
  const string dst = storepath::labelFile(storage::labelsDir(to), c.folder, storepath::pictureExt(storepath::fileName(c.label)));
  const string th = storepath::labelSibling(c.label, "thumb"), dth = storepath::labelSibling(dst, "thumb");
  const long size = storage::fileSize(c.label);
  if (size <= 0) return fail(Err::NotFound, "The label's file isn't there, so there's nothing to move.");
  const string room = libstore::roomFor(to, (uint64_t)size + 256 * 1024);
  if (!room.empty()) return fail(Err::Storage, room);
  storage::makeDirs(string(storepath::dirName(dst)));
  CardHold hold(true);  // one side is always the card
  if (!hold.ok) return fail(Err::Storage, sdcard::notIn());
  if (!copyChecked(vfs(c.label), vfs(dst)))
    return fail(Err::Storage, "The copy didn't match the original, so nothing was changed. Try again.");
  const bool hasThumb = fileThere(th) && copyChecked(vfs(th), vfs(dth));
  sdcard::noteWritten();
  const Result r = libstore::setLabel(collId, dst);
  if (!r.ok()) {
    unlinkIf(dst);
    if (hasThumb) unlinkIf(dth);
    return r;
  }
  unlinkIf(c.label);
  unlinkIf(th);
  tidy(c.label);
  bump(collId);
  *newPath = dst;
  return {};
}

// ------------------------------------------------------------------ the storage task

void requestScan() { scanWanted = true; }

bool idleStep() {
  if (media::storageQueued()) return false;
  std::unique_lock<std::mutex> l(mtx, std::try_to_lock);
  if (!l.owns_lock()) return false;
  if (scanWanted.exchange(false)) {
    importScan();
    return true;
  }
  return placeOne();
}

}  // namespace labels
