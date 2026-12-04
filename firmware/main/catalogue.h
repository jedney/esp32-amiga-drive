// catalogue.h - the software catalogue on the drive: the read-only AmigaDB file (lib/AmigaDb) in
// its own flash partition `amigadb` (docs/DESIGN.md, "Catalogue"), the `catalogue` console
// command, the `catalogue` state provider and the boot-time CRC check.
//
// The partition is mapped only for each use, never kept mapped: code runs from PSRAM so that
// flash writes don't stall USB, and a lasting mapping would bring that stall back (without
// ESP_PARTITION_MMAP_BLOCKS_WRITE) or hold every flash write off (with it). Each call below maps
// with BLOCKS_WRITE, does its work, copies the results out and unmaps, under one mutex. Inside a
// mapping nothing writes flash, takes another lock or waits, so a flash write waits at most a
// lookup (< 5 ms) or a search (< 100 ms). Callable from any task except the USB one, whatever its
// stack: IDF needs an internal stack while it changes a mapping, so a caller on a PSRAM stack has
// the map and unmap done by the `catmap` task (internal stack), waits for it, and does the rest itself.
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

#include "AmigaDb.h"

namespace catalogue {

// Finds the partition, checks the header (fast), registers the console command and the state
// provider, and starts the background CRC check. Without the partition, or with a bad header,
// the catalogue is off and everything else works. Before the web server starts.
void begin();

struct Info {
  bool present = false;      // usable (header fine, CRC not known to be bad)
  std::string reason;        // why not: "not flashed", "no partition", "bad header", ...
  uint16_t version = 0;
  uint32_t records = 0, disks = 0, images = 0, publishers = 0, buildDate = 0, bytes = 0;
  int crcOk = -1;            // -1 not checked yet, 0 bad, 1 good
  uint32_t openUs = 0, crcMs = 0;
};
Info info();
bool present();

struct Title {
  uint16_t rec = 0;
  std::string id, name, publisher;  // publisher "" for none
  uint16_t year = 0;                // 0 unknown
  uint8_t type = 0, discCount = 0;
};
struct Match {
  Title title;
  uint8_t disk = 0, of = 0;
};
struct Full {
  Title title;
  std::string url;  // "" for none
  std::vector<amigadb::Disk> disks;
  std::vector<amigadb::Image> images;
};

// Best matches first (lib/AmigaDb search tiers); max is capped at 50. *us: the time taken.
std::vector<Title> search(const std::string &query, size_t max, uint32_t *us = nullptr);
// Every title holding a disk with this CRC32 (several for a pack).
std::vector<Match> lookup(uint32_t crc, size_t max = 16, uint32_t *us = nullptr);
bool title(const std::string &id, Title *out);
bool entry(const std::string &id, Full *out);

// The whole-file CRC32 check, in 64 KB mapped pieces (flash writes get in between). Returns true
// if it matches; *ms the time. Also updates info().crcOk (a bad CRC turns the catalogue off).
bool verify(uint32_t *ms);

}  // namespace catalogue
