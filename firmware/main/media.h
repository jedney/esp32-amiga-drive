// media.h - the drive's media: storage, the collections (disk sets) it can insert, the inserted
// image, the eject gap, write protection and the disk-change latch. Thread-safe: the
// console/button (loop task), the web and the Greaseweazle protocol (gw_device) may call it
// concurrently. The collections come from the library (main/library_store.*), which hands
// media a fresh list after every change (setSets).
#pragma once
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "DiskSet.h"

namespace media {

// Mounts storage, creates the writable test images if missing, then starts the library
// (library_store), which supplies the collections. Returns false if storage failed (built-in
// disks still work).
bool begin();
bool storageOk();
// Where internal storage is mounted in the VFS: a storage path "/images/x.adf" is the file
// mountPoint() + "/images/x.adf". An SD card path "sd:/amiga/x.adf" is "/sd/amiga/x.adf".
const char *mountPoint();
std::string fullPath(const std::string &path);

// Collections (disk sets), in the library's order. Each SetDef carries the collection id.
// setSets() replaces the list under the lock, with no file I/O. The inserted collection is
// kept by id: its disk stays in when it is still part of it (the numbers are remapped); if
// the collection is gone, can't be inserted any more, or no longer holds the inserted disk,
// the disk is ejected (with a console line saying why).
void setSets(diskset::ParseResult sets);
const diskset::ParseResult &sets();  // the loop task only; other tasks use setsCopy()
diskset::ParseResult setsCopy();     // a copy taken under the lock (for other tasks, e.g. the web)
std::string currentSetId();          // the collection selected in the drive ("" none, "quick")
// The firmware's own default list (disks.txt format): the library imports it on a fresh drive.
const char *builtinDisksTxt();

// Control (console, button). Each returns false and prints why if it can't act.
// Console "insert <set> [disk]": the disk number is the last word if it is a number and the
// whole text isn't a set name.
bool insert(const char *text);
// Inserts disk `disk` (1-based; 0 = disk 1) of the named set. On failure returns false and, if
// err is given, puts the reason there in plain language instead of printing it. A collection
// with a disk in the Trashcan (SetDef::blocked) is refused with that reason.
bool insert(const std::string &setName, int disk, std::string *err);
// Quick insert: one disk on its own, as a transient collection "(quick) <name>" (id "quick").
// It isn't saved, and is dropped by the next insert or eject.
bool insertQuick(const std::string &name, const diskset::DiskRef &disk, std::string *err);
void remove();
bool next(std::string *err = nullptr);
void poll();  // call often from loop(): completes inserts after the eject gap
void setGapMs(uint32_t ms);
uint32_t gapMs();
void setForceWp(bool on);  // "opt wp on": treat every disk as write-protected
bool forceWp();

struct Status {
  std::string setName;  // empty = no set
  std::string setId;    // the collection id; "quick" for a quick insert
  int disk = -1;       // 0-based inserted disk, -1 = none
  int pendingDisk = -1;
  uint32_t gapRemainingMs = 0;  // until the pending disk goes in
  int count = 0;
  bool present = false, writeProtected = true, hd = false, diskChange = true;
  bool loading = false;         // inserted, its file still being read into RAM
  uint32_t unsavedSectors = 0;  // written by the host, not yet saved to the image files
  uint32_t orphanSectors = 0;   // ... of images whose SD card was taken out (see orphans())
  std::string path;
  std::vector<std::string> disks;  // the loaded set's disk paths, disk 1..N
};
Status status();

// True while sectors written by the host are not yet saved to their image files, including
// changes waiting for an SD card that was taken out (the LED stays dim red).
bool unsaved();

// Saves unsaved sectors now instead of after the idle delay; waits up to timeoutMs. Then closes
// the file kept open on the SD card. Returns true when everything that can be saved is saved
// (changes waiting for a card that is out are not: see orphans()).
bool flushNow(uint32_t timeoutMs);

// ---- The SD card (sdcard.*). Images on the card are kept open while inserted, saved in whole
// tracks and fsync'ed once per save. When the card goes, the disk on it leaves the drive; if the
// Amiga's changes to it weren't saved yet, the RAM copy is kept as an "orphan" until the same
// card comes back (then it's saved there), or the user saves it to internal storage or discards it.
// Orphans last until power-off.
struct Orphan {
  uint32_t id;
  std::string path;      // the image on the card it belongs to
  uint64_t card;         // that card's id (sdcard::cardId())
  uint32_t sectors;      // changed sectors not saved
  uint32_t bytes;        // the image's size
  uint32_t sinceMs;      // millis() when the card went
};
std::vector<Orphan> orphans();
// Writes the whole image to /images/<name>-recovered.adf (a free name) and adds it to the
// library. *newPath receives the file. False with *err (plain language).
bool saveOrphan(uint32_t id, std::string *newPath, std::string *err);
bool discardOrphan(uint32_t id);
// Messages for the user (the web UI shows them as toasts): "info" or "error".
void onNotice(std::function<void(const char *level, const std::string &text)> fn);

// Drive interface (gw_device).
bool present();
bool writeProtected();          // true with no disk, as most PC drives report
bool hd();
int sectorsPerTrack();          // 11 DD, 22 HD
bool diskChangeLatched();       // pin 34 low
void stepPulse();               // head step: clears the latch if a disk is present
uint32_t changeCount();         // bumps on every eject/insert (invalidates track caches)
// Reads 512-byte block n of the inserted disk (its RAM copy, so unsaved writes included).
bool readBlock(uint32_t block, uint8_t *buf);
uint32_t blocks();              // 1760 DD, 3520 HD, 0 = no disk
// Reads track (cyl*2+head): sectorsPerTrack()*512 bytes.
bool readTrack(int track, uint8_t *buf);
// Writes the sectors in validMask whose contents differ from the image. Image files are held in
// RAM: this returns at once and the storage task saves the sectors to the file later (see
// media.cpp). *changedMask receives the sectors that changed. Fails if write-protected or no disk.
bool writeTrack(int track, const uint8_t *data, uint32_t validMask, uint32_t *changedMask);

// Creates an empty (all-zero, unformatted) 880 KB image file, e.g. as the target of 'gw write'.
// Refuses to overwrite an existing file or one that is inserted / being saved.
bool newDisk(const char *path);

// Copies the built-in test_a/test_b to /images (writable copies for 'filea'/'savetest').
// overwrite=false only creates missing files.
// createMissing=false: only repair copies of the wrong size (at boot, once the library exists:
// the user may have moved the disks to the SD card).
bool seed(bool overwrite, bool createMissing = true, const std::vector<std::string> *paths = nullptr);
// Where a fresh drive keeps them (/images/filea/test_a.adf, /images/savetest/test_b.adf); `paths`
// (the same order) gives where they are now (the library moves files: libstore::seedTargets).
std::vector<std::string> seedPaths();

// True while this image file is inserted (or loading), or queued for the storage task: it
// mustn't be moved, overwritten or deleted.
bool fileInUse(const std::string &path);

// builtin:/embedded: images (in program flash).
std::vector<std::string> programImages();  // every one the firmware has, as paths
long programSize(const std::string &path);  // bytes, -1 if the firmware has no such image
bool readProgram(const std::string &path, uint32_t off, uint8_t *buf, uint32_t len);

// The storage task's spare time (library_store): `idle` runs whenever it has nothing queued
// (about every 100 ms); `flushed` after it saved changed sectors to a file. Both run in the
// storage task without the media lock, so they may do file I/O.
void setStorageHooks(std::function<void()> idle, std::function<void(const std::string &path)> flushed);
// True when a load or save is waiting: idle work stops and tries again later.
bool storageQueued();

}  // namespace media
