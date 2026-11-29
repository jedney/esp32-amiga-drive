// storage.h - the drive's two storage volumes as one: path resolution (internal LittleFS and the
// SD card), where new files go (settings storage.images / storage.labels), and background jobs
// that move disk images between the volumes. docs/DESIGN.md, "Storage" and "SD card".
#pragma once
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "StoragePaths.h"

namespace storage {

using storepath::Volume;

struct Resolved {
  std::string vfs;  // the path in the VFS ("/littlefs/images/x.adf", "/sd/amiga/images/x.adf"); "" if none
  Volume volume = Volume::None;
};
// Every storage path goes through here: "/images/x.adf", "sd:/amiga/images/x.adf".
Resolved resolve(const std::string &path);

// Whether the file exists / its size (-1 if not). An SD path while the card is out: missing,
// with no card access. Takes sdcard::Busy for SD paths.
bool exists(const std::string &path);
long fileSize(const std::string &path);
// Creates the directory (and its parents) if missing. False if it can't.
bool makeDirs(const std::string &dir);

enum class Kind { Images, Labels };
// The volume new files of this kind go to (storage.images / storage.labels: auto, internal, sd).
// Volume::None with *err (plain language) when the chosen volume can't be used now.
Volume targetFor(Kind k, std::string *err);
// The folder for new disk images on a volume: "/images" or "sd:/amiga/images".
std::string imagesDir(Volume v);
// The folder for label pictures on a volume: "/labels" or "sd:/amiga/labels".
std::string labelsDir(Volume v);

// Space on the drive's own storage.
struct Space {
  uint64_t totalB = 0, usedB = 0, freeB = 0;
};
Space internalSpace();

// ------------------------------------------------------------------ background jobs
struct Job {
  uint32_t id = 0;
  std::string kind;      // "move"
  std::string what = "disk";  // "disk" (diskId) or "label" (diskId is the collection's id)
  std::string state;     // "queued", "running", "done", "failed", "cancelled"
  std::string diskId, name, from, to;  // from/to: "internal" or "sd"
  std::string path;      // when done: the disk's new file
  uint64_t done = 0, total = 0;
  uint32_t batch = 0;    // jobs queued together share a batch number
  int k = 0, n = 0;      // this job is k of n in its batch
  std::string message;   // plain language: the outcome, or what went wrong
};
// Queues the move of one disk's file to the other volume (the library record follows). Returns
// the job id. The checks that need no file I/O are made first: an error comes back at once.
uint32_t queueMove(const std::string &diskId, Volume to, std::string *err, uint32_t batch = 0, int k = 1, int n = 1);
// The same for a collection's label picture and its thumbnail (main/label_store.*).
uint32_t queueLabelMove(const std::string &collId, Volume to, std::string *err, uint32_t batch = 0, int k = 1, int n = 1);
uint32_t newBatch();
std::vector<Job> jobs();  // the running and queued ones, then the 16 most recent finished
bool cancel(uint32_t id);
bool busy();              // a job is queued or running

void begin();  // settings, console command `storage`

}  // namespace storage
