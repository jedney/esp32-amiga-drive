// library_store.h - the drive's library (lib/Library) in PSRAM, saved as a journal in internal
// storage (/db/library.jsonl), with the file side of the Trashcan and the background checks of
// each disk (size, CRC32, SHA-1, volume name). docs/DESIGN.md, "Collections and the library".
//
// Thread-safe: one mutex guards the library. Writes append to the journal while holding it
// (never the media lock), so call them from a task that may do file I/O: a web worker (ASYNC
// route), the console, the storage task. After every change media gets the new collections
// (media::setSets) and rev() goes up.
#pragma once
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "Library.h"
#include "StoragePaths.h"

namespace libstore {

// Replays the journal, or on a fresh drive imports /disks.txt (or the built-in list), adds the
// firmware's own disks and the images in /images, and writes the journal. Then hands the
// collections to media. Called by media::begin() after mounting. Without storage the library
// lives in RAM only (from the built-in list) and nothing is saved.
void begin(bool storageOk);
// True once the library's journal exists (false on a fresh drive). Callable before begin().
bool hasJournal();

// Runs fn with the library locked. Keep it short: no file I/O, no printing to slow outputs.
void read(const std::function<void(const library::Library &)> &fn);
// Runtime flags (call inside read()): the disk's file doesn't exist; its checks are out of date.
bool missing(const library::Disk &d);
// Bumps on every change: clients refetch their lists when it moves.
uint32_t rev();
struct Counts {
  uint32_t rev, disks, collections, trashDisks, trashCollections;
};
Counts counts();  // cached: cheap enough for the 250 ms state provider

// Writes. Each refreshes media's collections.
library::Result putDisk(const library::Disk &d);
// A file disk belongs to one collection (its file lives in that collection's folder, below). A
// file disk newly put into this collection that another collection already holds is copied
// first (a new disk, its file next to the original, then moved into this collection's folder),
// and the copy goes in instead; *copied counts them. The copies are deleted again if the
// collection is refused. Copying takes a second or so per disk on the SD card, ~11 s in the
// drive's memory: call it from a task that may take that long (a web worker, the console).
library::Result putCollection(const library::Collection &c, int *copied = nullptr);
library::Result putTag(const library::Tag &t);
// A collection's label picture path ("" for none): one journal line. main/label_store.* calls it
// after moving the files.
library::Result setLabel(const std::string &collId, const std::string &path);
// Queues lastSeen = now, for the storage task to save (one journal line; nothing while the clock
// isn't set). No file I/O, so the main loop may call it. rfid.cpp calls it at most once an hour
// per tag.
void touchTag(const std::string &uid);
// The Trashcan. A disk's file moves to <volume>/trash/<id>-<file> and back on restore (with
// " (restored)" added to the name if the old one is taken). A disk in the drive, or in the
// collection in the drive, can't be trashed (Err::Conflict, "Eject it first"). Trashing the
// collection in the drive ejects it. purge() deletes the record and its file.
library::Result trash(library::Kind k, const std::string &id);
library::Result restore(library::Kind k, const std::string &id);
library::Result purge(library::Kind k, const std::string &id);
struct EmptyReport {
  int disks = 0, collections = 0;
  uint64_t bytes = 0;                // freed
  std::vector<std::string> problems;  // plain language, one per item that couldn't be removed
};
library::Result emptyTrash(EmptyReport *rep);
uint64_t trashBytes();  // the space the Trashcan's files take (stat per trashed disk)
// The collection order: the ids given first, in that order; the rest keep theirs after them.
library::Result reorder(const std::vector<std::string> &ids);
library::ImportReport importText(const std::string &text);
std::string exportText();

// Moving a disk's file between the drive's memory and the SD card (storage jobs). checkMove()
// makes the checks that need no file I/O: the disk exists, isn't a system disk, isn't in the
// Trashcan, isn't already there, isn't in the drive or in the collection in the drive (as for the
// Trashcan), and the card is in. moveDisk() copies the file to "<dest>.part" in 32 KB pieces,
// computing its CRC32, fsyncs, reads the copy back and compares (and with the record's CRC32,
// if known), renames it, points the record at it, then deletes the original. progress(done,
// total) returns false to stop: the original stays, the part file is deleted (*cancelled).
library::Result checkMove(const std::string &id, storepath::Volume to, std::string *name = nullptr,
                          std::string *fromVolume = nullptr);
library::Result moveDisk(const std::string &id, storepath::Volume to,
                         const std::function<bool(uint64_t done, uint64_t total)> &progress, std::string *newPath,
                         bool *cancelled);

// New image files: uploads and blank disks. roomFor(): "" if a new file of n bytes fits on the
// volume (with 64 KB to spare), else a plain-language reason. addImage() writes the image (a whole
// ADF in RAM) as "<images dir>/<fileName>.part" in 32 KB pieces, fsyncs and renames it (a free
// name: "x (2).adf" when taken), then adds the record `disk` (its path, bytes, hd and, when
// empty, added are set here), deleting the file again if that fails. With `collection`, the disk
// also goes into it at `position` (1-based; 0 = at the end); *collErr says why when it couldn't
// (the disk is added all the same). r.id: the new disk; *path: its file.
struct NewImage {
  storepath::Volume volume = storepath::Volume::Internal;
  std::string fileName;    // storepath::safeImageName()
  library::Disk disk;
  std::string collection;  // a collection id, "" for none
  int position = 0;
};
std::string roomFor(storepath::Volume v, uint64_t n);
library::Result addImage(const uint8_t *data, size_t n, NewImage &img, std::string *path, std::string *collErr);

// ---- The layout: <images dir>/<collection folder>/<file> ("/images", "sd:<sd.root>/images"); a
// disk in no collection in the images dir itself (lib/Library placeFor). In its spare time the
// storage task moves files to where they belong (after a new collection, a rename, a disk taken
// out of its collection, or files copied in on a PC), one at a time, never a disk of the
// collection in the drive (media follows the inserted disk by its path), and gives each extra
// collection holding a file disk a copy of its own (sharedFileDisks).
//
// ---- Scan and import. The storage task walks both images dirs (4 folders deep) for .adf files no
// disk uses, at power-up, whenever the SD card is mounted, and on requestScan(); it reads one file
// per spare moment (CRC32, volume name, DOS type, catalogue titles), then imports them all:
//   - a file with the CRC32 and size of a disk whose file is missing: that disk's file again (relinked)
//   - a file directly in an images dir: a new disk without a collection
//   - files in a folder: the collection whose folder that is gets them (at most 10 disks), or a new
//     collection named after the folder (its title and catalogue link when the catalogue agrees on
//     every disk), in disk order ("Disk 2 of 3" in the name or the catalogue), then by name.
// New disks are named after their files (DiskName.h). A notice (onNotice) says what was added.
struct TitleMatch {
  std::string id, name;
  int disk = 0, of = 0;
};
struct FoundFile {
  std::string path;
  uint32_t bytes = 0;
  bool image = false;              // the size of an ADF (880 KB or 1.76 MB)
  bool readable = true;
  std::string crc32, volume, dos;  // images only
  std::vector<TitleMatch> catalogue;  // every catalogue title holding this CRC32
  std::string outcome;             // "added", "relinked", "not_image", "unreadable", "skipped"
  std::string diskId, collId, collName, why;  // the disk made or found; its collection; why skipped
};
struct ScanReport {
  std::string finished;              // ISO time, "" while the clock isn't set
  std::vector<FoundFile> found;
  std::vector<std::string> missing;  // disk ids whose files are still missing
  std::vector<std::string> madeCollections, grewCollections;  // collection names
  int added = 0, relinked = 0;
  bool sd = false;                   // the SD card was scanned
  bool cancelled = false;
};
struct ScanState {
  uint32_t id = 0;
  std::string state = "none";        // none, running, done, cancelled
  size_t done = 0, total = 0;        // files read, files to read
  std::string current, message, started;
  bool hasReport = false;
  ScanReport report;                 // the last finished scan
};
uint32_t requestScan();   // returns the scan's id (the running one's, if one is running)
void cancelScan();        // stops reading; what was read is imported
ScanState scanState();
// Called in the storage task while a scan runs (at most every 250 ms) and when it ends.
void onScanProgress(std::function<void(const ScanState &)> fn);
// Messages for the user (the web UI shows them as toasts): "info" or "error". Storage task.
void onNotice(std::function<void(const char *level, const std::string &text)> fn);
// The writable test disks' files now: for each default path (media::seedPaths), the path of the
// library's disk with that file name in the drive's memory, if it moved; else the default.
std::vector<std::string> seedTargets(const std::vector<std::string> &defaults);
// Adds an image file already on storage (found by a rescan) as a disk without a collection,
// named after its file (title, year and publisher from the name, lib/Library DiskName.h).
library::Result importFile(const std::string &path);

// Insert a collection by id (disk 1-based, 0 = disk 1), or one disk on its own (quick insert).
bool insertCollection(const std::string &id, int disk, std::string *err);
bool insertDisk(const std::string &id, std::string *err);

// Maintenance.
void reload();                     // re-read the journal (console `reload`)
bool compact(std::string *msg);    // rewrite the journal now
int rescan();  // image files in /images the library lacks become disks without a collection; missing flags again
void addFile(const std::string &path);              // a new image file (newdisk): an unassigned disk
void filesChanged(const std::vector<std::string> &paths);  // rewritten outside the drive's saves (seed)
struct Stats {
  size_t disks, collections, tags, trashDisks, trashCollections;
  size_t journalBytes, liveBytes, journalLines, skippedLines;
  uint32_t compactions;
  std::string lastCompaction;  // ISO time, or "" (not since boot, or the clock wasn't set)
  bool saved;                  // false: RAM only (no storage, or locked)
  std::string problem;         // why it isn't saved ("" if it is)
  size_t pendingChecks;        // disks whose size/CRC/SHA-1/volume aren't known yet
};
Stats stats();

// Main loop: notices the collection going into the drive. Saves it for drive.startup = last (NVS),
// and queues its lastInserted for the storage task.
void service();
// Saves the queued lastInserted and lastSeen times now. File I/O: call it before a restart, from a
// task that may wait (a web worker).
void savePending();
// The collection to insert at power-up (drive.startup), or "" for none.
std::string startupCollection();

// ---- Maintenance (main/backup.*): a restore or factory reset rewrites the library's files, so
// nothing else may change them meanwhile. freeze() makes every library write fail with `why`
// and stops the storage task's spare-time work (moves, scans, checks, compaction), waiting for
// the step in progress. thaw() undoes it (a restore that failed). The drive restarts after a
// restore or reset that went ahead, still frozen.
void freeze(const std::string &why);
void thaw();
bool isFrozen();
// The library as a fresh journal (compacted), taken under the lock. Returns its bytes.
size_t snapshot(std::string *text);
// Where a disk's file is: its path, or for a disk in the Trashcan, its file in the volume's
// trash folder ("" for a system disk). Call inside read().
std::string fileOf(const library::Disk &d);
// The memory resource the library uses (PSRAM), for a second library (a backup being restored).
std::pmr::memory_resource *psram();
const char *journalPath();  // "/db/library.jsonl"

}  // namespace libstore
