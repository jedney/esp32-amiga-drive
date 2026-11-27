// media.h - the drive's media: storage, disk sets (disks.txt), the inserted image, the eject
// gap, write protection and the disk-change latch. Thread-safe: the console/button (loop task)
// and the Greaseweazle protocol (gw_device) may call it concurrently.
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

#include "DiskSet.h"

namespace media {

// Mounts storage, creates the writable test images if missing, loads /disks.txt (or the
// built-in list). Returns false if storage failed (built-in disks still work).
bool begin();
bool storageOk();
// Where storage is mounted in the VFS: a storage path "/images/x.adf" is the file
// mountPoint() + "/images/x.adf".
const char *mountPoint();
std::string fullPath(const std::string &path);

// Disk sets.
void reload();  // re-read /disks.txt
const diskset::ParseResult &sets();
diskset::ParseResult setsCopy();  // a copy taken under the lock (for other tasks, e.g. the web)
bool usingBuiltinList();

// Control (console, button). Each returns false and prints why if it can't act.
// Console "insert <set> [disk]": the disk number is the last word if it is a number and the
// whole text isn't a set name.
bool insert(const char *text);
// Inserts disk `disk` (1-based; 0 = disk 1) of the named set. On failure returns false and, if
// err is given, puts the reason there in plain language instead of printing it.
bool insert(const std::string &setName, int disk, std::string *err);
void remove();
bool next(std::string *err = nullptr);
void poll();  // call often from loop(): completes inserts after the eject gap
void setGapMs(uint32_t ms);
uint32_t gapMs();
void setForceWp(bool on);  // "opt wp on": treat every disk as write-protected
bool forceWp();

struct Status {
  std::string setName;  // empty = no set
  int disk = -1;       // 0-based inserted disk, -1 = none
  int pendingDisk = -1;
  uint32_t gapRemainingMs = 0;  // until the pending disk goes in
  int count = 0;
  bool present = false, writeProtected = true, hd = false, diskChange = true;
  bool loading = false;         // inserted, its file still being read into RAM
  uint32_t unsavedSectors = 0;  // written by the host, not yet saved to the image files
  std::string path;
  std::vector<std::string> disks;  // the loaded set's disk paths, disk 1..N
};
Status status();

// True while sectors written by the host are not yet saved to their image files.
bool unsaved();

// Saves unsaved sectors now instead of after the idle delay; waits up to timeoutMs.
// Returns true when everything is saved.
bool flushNow(uint32_t timeoutMs);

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
bool seed(bool overwrite);

}  // namespace media
