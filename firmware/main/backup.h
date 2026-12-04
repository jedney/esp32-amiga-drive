// backup.h - backups of the drive (settings, the library, label pictures and disk images) as a
// tar file, restores from them, and the factory reset. docs/DESIGN.md, "Backup and restore".
//
// A backup is a tar (lib/Tar), in this order:
//   manifest.json   {format, fw, created, host, serial, parts, counts, bytes, catalogue, missing}
//   settings.json   the settings' values ({"key": value}); passwords and keys only with "secrets"
//   library.jsonl   the library, compacted (disks, collections, tags, the Trashcan)
//   internal/<path> sd/<path>   files, at their paths on each volume: the collections' label
//                   pictures and thumbnails, then the disk images (the Trashcan's too)
// The catalogue is never in a backup: it's read-only and comes with the firmware's tools.
//
// A restore reads the tar as it arrives (from the browser or the SD card) and changes nothing
// until all of it has arrived and been written: files go to "<path>.restore" beside their place,
// the library to /db/library.jsonl.restore. Then the disk is ejected, the files renamed into place,
// the settings applied, a report saved (/db/restore-report.json), and the drive restarts. A failure
// deletes what was written. "merge" adds the backup to what's here (lib/Library merge(): ids,
// names and files that clash are renamed); "replace" makes the drive what the backup says.
//
// Everything here does file I/O and may take minutes: call it from a web worker or a job task.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

namespace backup {

enum Part : uint32_t {
  SETTINGS = 1,
  SECRETS = 2,  // the Wi-Fi password and the OpenAI key, in plain text, inside settings.json
  LIBRARY = 4,
  LABELS = 8,
  IMAGES_INTERNAL = 16,
  IMAGES_SD = 32,
  ALL = 63,
};
constexpr int FORMAT = 1;  // manifest.json's "format"; a backup with a higher one is refused
constexpr uint32_t DEFAULT_PARTS = SETTINGS | LIBRARY | LABELS;

// "settings,secrets,library,labels,images-internal,images-sd" -> bits. "" -> `dflt`.
bool parseParts(const std::string &csv, uint32_t *parts, std::string *err, uint32_t dflt = DEFAULT_PARTS);
std::string partsCsv(uint32_t parts);

// One maintenance job at a time (a backup to the SD card, a restore, a firmware update, a reset).
// claim() is false, with *what (plain language) when another one runs.
bool claim(const char *job, std::string *what);
void release();
struct Claim {
  bool ok;
  std::string busyWith;
  explicit Claim(const char *job) : ok(claim(job, &busyWith)) {}
  ~Claim() {
    if (ok) release();
  }
  Claim(const Claim &) = delete;
  Claim &operator=(const Claim &) = delete;
};

// The sizes of each part (stat of each file; the library and settings measured).
struct Estimate {
  uint64_t settings = 0, library = 0, labels = 0, imagesInternal = 0, imagesSd = 0;
  uint32_t labelFiles = 0, imageFilesInternal = 0, imageFilesSd = 0;
  bool sdIn = false;  // the card was in (its files counted)
  uint64_t total(uint32_t parts) const;
};
Estimate estimate();

// "ard-backup-<host>-<YYYYMMDD-HHMM>.tar": the drive's clock, else nowEpoch (the browser's).
std::string fileName(int64_t nowEpoch);

// Writes a backup to `sink` (pieces of up to 16 KB). progress(done, total) every 100 ms or so.
// "" when it's complete, else why not (plain language). The caller saves the drive's unsaved
// disk changes first (media::flushNow): the disk in the drive is read from its RAM copy anyway.
using Sink = std::function<bool(const uint8_t *p, size_t n)>;
using Progress = std::function<void(uint64_t done, uint64_t total)>;
std::string write(uint32_t parts, int64_t nowEpoch, const Sink &sink, const Progress &progress = {});

// ---- Backups on the SD card: <sd.root>/backups/<name>.tar
struct Job {
  uint32_t id = 0;
  std::string kind;   // "backup", "restore", "update"
  std::string state = "none";  // none, running, done, failed, cancelled
  std::string name, message;
  uint64_t done = 0, total = 0;
};
// Starts writing a backup to the card in the background (WebSocket "job" messages, kind
// "backup"). 0 with *err when it can't start.
uint32_t startToSd(uint32_t parts, int64_t nowEpoch, std::string *err);
void cancelJob();
Job job();  // the last (or running) backup job
struct SdBackup {
  std::string name;
  uint64_t bytes = 0;
  std::string manifest;  // its manifest.json ("" if it couldn't be read)
};
// The backups on the card, newest first. False with *err when the card isn't in.
bool listSd(std::vector<SdBackup> *out, std::string *err);
bool removeSd(const std::string &name, std::string *err);
// "" when the name is a backup's file name ("x.tar", no folders), else why not.
std::string checkName(const std::string &name);
std::string sdPath(const std::string &name);  // "sd:<root>/backups/<name>"

// ---- Restore
enum class Mode { Merge, Replace };
// Reads up to len bytes into buf: the count, 0 at the end, -1 when the sender stopped.
using Source = std::function<int(uint8_t *buf, size_t len)>;
struct Result {
  bool ok = false;
  int status = 200;        // for the web API
  std::string code, message;
  std::string reportJson;  // the report (also when it failed: what was refused)
};
// The whole restore. On success the drive has changed and must restart now (the caller replies,
// then calls restartSoon()). `length`: the tar's size if known (0 = unknown), for progress.
Result restore(Mode mode, uint32_t parts, uint64_t length, const Source &src, const Progress &progress = {});
// The report the last restore saved (read once: it's deleted), or "" for none.
std::string takeReport();

// ---- Factory reset (then the drive must restart):
//   Settings     every setting back to its default (NVS namespace "ard"): Wi-Fi, allowlist, keys...
//   Library      the settings, and the library (/db). Image and label files stay; the next start
//                finds them again (as disks without a collection).
//   Everything   the drive's own storage formatted (the test disks come back). The SD card only
//                with eraseSd: its <sd.root> folder is deleted. The catalogue is never erased.
enum class Scope { Settings, Library, Everything };
bool parseScope(const std::string &s, Scope *out);
std::string factoryReset(Scope s, bool eraseSd);  // "" when done, else why not

// Restarts after `ms` (a reply can still go out). Saves the queued library times first unless
// the library is frozen.
void restartSoon(uint32_t ms);

// The console commands `backup` and `factory-reset`.
void begin();

}  // namespace backup
