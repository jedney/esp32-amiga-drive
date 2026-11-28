// DiskSet.h - disk sets (disks.txt), the insert/eject/cycle state machine, the drive's
// disk-change latch, and BOOT-button debouncing. Plain C++17, no ESP-IDF dependencies.
// See docs/DESIGN.md.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace diskset {

constexpr int MAX_DISKS = 10;
constexpr uint32_t DEFAULT_GAP_MS = 1500;

struct DiskRef {
  std::string path;       // "builtin:<name>", "embedded:<name>", "/images/<file>" or "sd:/<path>"
  bool readOnly = false;  // '!' prefix in disks.txt
};

struct SetDef {
  std::string name;
  std::vector<DiskRef> disks;  // disk 1..N
  std::string id;              // the library collection's id ("c7"); "" from parse()
  std::string blocked;         // why it can't be inserted now (plain language); "" = it can
};

struct ParseResult {
  std::vector<SetDef> sets;
  std::vector<std::string> warnings;  // one line per problem, with the line number
};

// Parses disks.txt:
//   # comment
//   name,disk1[,disk2...]        up to 10 disks, numbered 1..N in the order given
//   path = builtin:<name> | embedded:<name> | /images/<file> | sd:/<path>; prefix '!' = read-only
// Set names are case-insensitive and may contain spaces; a repeated name keeps the first
// definition.
ParseResult parse(const char *text);

// Index of the set with this name (case-insensitive, surrounding spaces ignored), or -1.
int findSet(const ParseResult &r, const char *name);

// Splits "insert <set> [disk]": the disk number (1-based) is the last word if it is a number
// and the whole text isn't itself a set name (a set may be called "Lemmings 2"). Returns the set
// index (or -1) and sets *disk to the 1-based disk number given, 0 if none.
int findSetAndDisk(const ParseResult &r, const std::string &text, int *disk);

// builtin: and embedded: images live in program flash, so they are always write-protected.
bool isProgramImage(const std::string &path);

// ---------------------------------------------------------------------------------------------
// Insert / eject / cycle state machine. Time is passed in (ms) so it can be unit-tested.
// The caller acts on the events: Eject = close the image, Insert = open set/disk.
class Changer {
public:
  enum class EventType { Eject, Insert };
  struct Event {
    EventType type;
    int set;    // set index
    int disk;   // 0-based
    int count;  // disks in the set
  };

  void setGapMs(uint32_t ms) { gapMs_ = ms; }
  uint32_t gapMs() const { return gapMs_; }

  // Console "insert <set> [disk]": eject any disk, then insert disk startDisk (0-based; after the
  // gap if a disk was in, so the host sees the change; at once if the drive was empty).
  // A startDisk outside 0..count-1 inserts disk 1.
  void insertSet(int set, int count, uint32_t now, int startDisk = 0);
  // Console "remove" / long press: eject; the drive stays empty and no set is selected.
  void remove(uint32_t now);
  // BOOT / "next": eject disk k, hold empty for the gap, insert k+1 (wrapping; N = 1 re-inserts).
  // Pressing again during the gap advances the pending disk. Returns false if no set is selected.
  bool next(uint32_t now);
  // Completes a pending insert once the gap has passed.
  void poll(uint32_t now);
  // The caller couldn't open the inserted image: the drive is empty (no Eject event).
  void mediaFailed();
  // The set list was replaced and the selected set kept: it is now index `set` with `count`
  // disks, the inserted disk is now `disk` and the pending one `pendingDisk` (0-based; -1 where
  // there is none). No events: the disk in the drive doesn't change.
  void remap(int set, int count, int disk, int pendingDisk);

  bool popEvent(Event &e);

  int set() const { return set_; }                // -1 = none selected
  int count() const { return count_; }
  int disk() const { return inserted_ ? disk_ : -1; }
  bool inserted() const { return inserted_; }
  bool pending() const { return pending_; }
  int pendingDisk() const { return pending_ ? pendingDisk_ : -1; }
  // Time left before the pending disk goes in (0 when nothing is pending).
  uint32_t gapRemaining(uint32_t now) const;

  // Disk-change line (pin 34, active low): latched at power-up and on every eject; cleared only
  // by a head-step pulse while a disk is present (Seek with movement, recalibration, NoClickStep).
  bool diskChangeLatched() const { return latched_; }
  void stepPulse();  // returns nothing: check diskChangeLatched() afterwards

private:
  void eject(uint32_t now);
  void push(EventType t, int disk);

  uint32_t gapMs_ = DEFAULT_GAP_MS;
  int set_ = -1, count_ = 0, disk_ = 0, pendingDisk_ = 0;
  bool inserted_ = false, pending_ = false, latched_ = true;
  uint32_t ejectAt_ = 0;
  std::vector<Event> events_;
};

// ---------------------------------------------------------------------------------------------
// Push-button debouncer. A short press is reported on release; a long press is reported once,
// while still held, when it reaches longMs (and no short press follows it).
class Button {
public:
  // Short: released before longMs. Long: held longMs (fires once, while held). VeryLong: still
  // held at veryLongMs (fires once, after Long). Neither hold gives a Short on release.
  enum class Event { None, Short, Long, VeryLong };
  explicit Button(uint32_t debounceMs = 50, uint32_t longMs = 1500, uint32_t veryLongMs = 10000)
      : debounceMs_(debounceMs), longMs_(longMs), veryLongMs_(veryLongMs) {}
  // pressed = raw level (true = button down); call often.
  Event update(bool pressed, uint32_t now);
  bool down() const { return stable_; }

private:
  uint32_t debounceMs_, longMs_, veryLongMs_;
  bool stable_ = false, raw_ = false, longFired_ = false, veryLongFired_ = false;
  uint32_t rawSince_ = 0, pressedAt_ = 0;
};

}  // namespace diskset
