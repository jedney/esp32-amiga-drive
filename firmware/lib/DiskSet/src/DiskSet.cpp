// DiskSet.cpp - see DiskSet.h.
#include "DiskSet.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

namespace diskset {

namespace {

std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && isspace((unsigned char)s[a])) a++;
  while (b > a && isspace((unsigned char)s[b - 1])) b--;
  return s.substr(a, b - a);
}

bool iequals(const std::string &a, const std::string &b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
  return true;
}

bool startsWith(const std::string &s, const char *p) { return s.compare(0, strlen(p), p) == 0; }

std::string where(int line) {
  char b[24];
  snprintf(b, sizeof b, "line %d: ", line);
  return b;
}

}  // namespace

bool isProgramImage(const std::string &path) {
  return startsWith(path, "builtin:") || startsWith(path, "embedded:");
}

ParseResult parse(const char *text) {
  ParseResult r;
  if (!text) return r;
  int lineNo = 0;
  const char *p = text;
  while (*p) {
    const char *nl = strchr(p, '\n');
    std::string line = trim(nl ? std::string(p, nl - p) : std::string(p));
    p = nl ? nl + 1 : p + strlen(p);
    lineNo++;
    if (line.empty() || line[0] == '#') continue;

    // Split on commas.
    std::vector<std::string> f;
    size_t s = 0;
    for (;;) {
      size_t c = line.find(',', s);
      f.push_back(trim(line.substr(s, c == std::string::npos ? std::string::npos : c - s)));
      if (c == std::string::npos) break;
      s = c + 1;
    }
    SetDef set;
    set.name = f[0];
    if (set.name.empty()) {
      r.warnings.push_back(where(lineNo) + "missing set name");
      continue;
    }

    for (size_t i = 1; i < f.size(); i++) {
      std::string item = f[i];
      DiskRef ref;
      if (!item.empty() && item[0] == '!') { ref.readOnly = true; item = trim(item.substr(1)); }
      if (item.empty()) {
        r.warnings.push_back(where(lineNo) + "empty disk entry");
        continue;
      }
      if (!startsWith(item, "builtin:") && !startsWith(item, "embedded:") && item[0] != '/' &&
          !startsWith(item, "sd:/")) {
        r.warnings.push_back(where(lineNo) + "bad path (want builtin:, embedded:, /... or sd:/...): " + item);
        continue;
      }
      if ((int)set.disks.size() == MAX_DISKS) {
        r.warnings.push_back(where(lineNo) + "more than 10 disks; extra ignored: " + item);
        continue;
      }
      ref.path = item;
      set.disks.push_back(ref);
    }

    if (set.disks.empty()) {
      r.warnings.push_back(where(lineNo) + "set '" + set.name + "' has no usable disks");
      continue;
    }
    if (findSet(r, set.name.c_str()) >= 0) {
      r.warnings.push_back(where(lineNo) + "duplicate set '" + set.name + "' ignored");
      continue;
    }
    r.sets.push_back(set);
  }
  return r;
}

int findSet(const ParseResult &r, const char *name) {
  std::string n = trim(name ? name : "");
  for (size_t i = 0; i < r.sets.size(); i++)
    if (iequals(r.sets[i].name, n)) return (int)i;
  return -1;
}

int findSetAndDisk(const ParseResult &r, const std::string &text, int *disk) {
  *disk = 0;
  const std::string t = trim(text);
  int s = findSet(r, t.c_str());
  if (s >= 0) return s;
  const size_t sp = t.find_last_of(" \t");
  if (sp == std::string::npos) return -1;
  const std::string last = t.substr(sp + 1);
  if (last.empty() || last.size() > 3 || last.find_first_not_of("0123456789") != std::string::npos) return -1;
  s = findSet(r, t.substr(0, sp).c_str());
  if (s >= 0) *disk = atoi(last.c_str());
  return s;
}

// ---------------------------------------------------------------------------------------------

void Changer::push(EventType t, int disk) { events_.push_back({t, set_, disk, count_}); }

void Changer::eject(uint32_t now) {
  if (!inserted_) return;
  push(EventType::Eject, disk_);
  inserted_ = false;
  latched_ = true;
  ejectAt_ = now;  // starts the gap
}

void Changer::insertSet(int set, int count, uint32_t now, int startDisk) {
  if (count <= 0) return;
  if (startDisk < 0 || startDisk >= count) startDisk = 0;
  if (inserted_)
    eject(now);
  else if (!pending_)
    ejectAt_ = now - gapMs_;  // drive already empty: insert at once
  // else: a gap is already running; it continues from its original eject.
  set_ = set;
  count_ = count;
  pending_ = true;
  pendingDisk_ = startDisk;
  poll(now);
}

uint32_t Changer::gapRemaining(uint32_t now) const {
  if (!pending_) return 0;
  const uint32_t gone = now - ejectAt_;
  return gone >= gapMs_ ? 0 : gapMs_ - gone;
}

void Changer::remove(uint32_t now) {
  eject(now);
  pending_ = false;
  set_ = -1;
  count_ = 0;
}

bool Changer::next(uint32_t now) {
  if (set_ < 0 || count_ <= 0) return false;
  if (pending_) {
    pendingDisk_ = (pendingDisk_ + 1) % count_;
    return true;
  }
  // After a failed insert the drive is already empty: start the gap now and move on.
  if (inserted_)
    eject(now);
  else
    ejectAt_ = now;
  pending_ = true;
  pendingDisk_ = (disk_ + 1) % count_;
  return true;
}

void Changer::poll(uint32_t now) {
  if (!pending_ || (uint32_t)(now - ejectAt_) < gapMs_) return;
  pending_ = false;
  disk_ = pendingDisk_;
  inserted_ = true;
  push(EventType::Insert, disk_);
}

void Changer::mediaFailed() { inserted_ = false; }

void Changer::remap(int set, int count, int disk, int pendingDisk) {
  set_ = set;
  count_ = count;
  if (inserted_ && disk >= 0 && disk < count) disk_ = disk;
  else if (disk_ >= count) disk_ = 0;  // nothing in: "next" starts from a valid disk
  if (pending_) pendingDisk_ = pendingDisk >= 0 && pendingDisk < count ? pendingDisk : 0;
}

void Changer::stepPulse() {
  if (inserted_) latched_ = false;
}

bool Changer::popEvent(Event &e) {
  if (events_.empty()) return false;
  e = events_.front();
  events_.erase(events_.begin());
  return true;
}

// ---------------------------------------------------------------------------------------------

Button::Event Button::update(bool pressed, uint32_t now) {
  if (pressed != raw_) {
    raw_ = pressed;
    rawSince_ = now;
  }
  if (raw_ != stable_ && (uint32_t)(now - rawSince_) >= debounceMs_) {
    stable_ = raw_;
    if (stable_) {
      pressedAt_ = now;
      longFired_ = veryLongFired_ = false;
    } else if (!longFired_) {
      return Event::Short;
    }
  }
  if (stable_ && !longFired_ && (uint32_t)(now - pressedAt_) >= longMs_) {
    longFired_ = true;
    return Event::Long;
  }
  if (stable_ && longFired_ && !veryLongFired_ && (uint32_t)(now - pressedAt_) >= veryLongMs_) {
    veryLongFired_ = true;
    return Event::VeryLong;
  }
  return Event::None;
}

}  // namespace diskset
