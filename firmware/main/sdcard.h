// sdcard.h - the microSD card: the SDMMC host in 4-bit SD mode (main/pins.h), FAT mounted at /sd,
// the card-detect pin and CMD13 polls, hot-removal handling, format, speed tests, the `sd` console
// command and the `sd` state provider. docs/DESIGN.md, "SD card".
//
// Threads: one task ("sd", core 1, its stack in PSRAM) owns mounting and unmounting. Every other
// task that touches files on /sd holds an sdcard::Busy while it does: the task skips its status
// poll (CMD13) while any is held, and waits for them to end before it unmounts.
#pragma once
#include <stdint.h>

#include <functional>
#include <string>

namespace sdcard {

constexpr const char *MOUNT = "/sd";  // the VFS mount point; library paths are "sd:/<path>"

// Settings (sd.mhz, sd.root), the card-detect pin, the console command, the state provider, and a
// first mount attempt, so that a collection on the card can go in at power-up. Call before media::begin().
void begin();
// Starts the SD task: card detect, status polls, automatic mounting. Call once the listeners are in.
void start();

bool mounted();  // mounted and usable (not being unmounted or formatted)

struct Info {
  bool present = false;   // a card is in (mounted, or there but not usable: see error)
  bool mounted = false;
  bool ejected = false;   // unmounted by "Safely remove": stays so until the card is taken out
  std::string type;       // "SDSC", "SDHC", "SDXC"
  std::string name;       // the card's product name (CID)
  std::string fs;         // "FAT32", "FAT16", "FAT12"
  std::string error;      // plain language: why a card that's there can't be used
  uint64_t totalB = 0, freeB = 0;  // the file system's size and free space
  uint64_t cardB = 0;     // the card's capacity
  int khz = 0;            // the bus clock
  int bits = 0;           // the bus width: 4 (1 if the card couldn't do 4-bit)
  bool highSpeed = false; // the card agreed to high speed (40 MHz)
  uint64_t cardId = 0;    // CID serial + capacity: tells whether the same card came back
  uint32_t mounts = 0, removals = 0;
};
Info info();
uint64_t cardId();         // of the mounted card, 0 if none
std::string root();        // the drive's folder on the card (setting sd.root), e.g. "/amiga"
std::string folder(const char *sub);  // "sd:/amiga/images" for "images"

// Held by every file operation on /sd. False (and nothing may touch /sd) when the card isn't
// mounted or is being unmounted. Keep it for the whole operation (open .. close).
class Busy {
public:
  Busy();
  ~Busy();
  Busy(const Busy &) = delete;
  Busy &operator=(const Busy &) = delete;
  explicit operator bool() const { return ok_; }

private:
  bool ok_;
};

// The message for a card that isn't there.
const char *notIn();

// Something was written or deleted: the free space is read again (in the SD task).
void noteWritten();

// These run in the SD task and wait for it. Each returns false with a plain message on failure.
bool eject(std::string *msg);      // unmount ("Safely remove"); remounted when the card comes back
bool mountNow(std::string *msg);   // mount again after an eject, without taking the card out
bool format(std::string *msg);     // FAT32, 32 KB clusters; erases the card
struct Speed {
  bool ok = false;
  std::string error;
  uint32_t bytes = 0;
  double writeMBs = 0, readMBs = 0;
};
// Writes `bytes` of pseudo-random data to <root>/.speedtest in 32 KB blocks, fsync, reads it back
// comparing each block's CRC32, deletes it.
Speed speedTest(uint32_t bytes);

// Called in the SD task. Unmounting: before the card is unmounted (close every file on it);
// `removed` = the card was pulled out (not a deliberate eject or format). Mounted: after it is
// mounted and the folders exist. Unmounted: after.
enum class Event { Mounted, Unmounting, Unmounted };
void onEvent(std::function<void(Event e, uint64_t cardId, bool removed)> fn);

}  // namespace sdcard
