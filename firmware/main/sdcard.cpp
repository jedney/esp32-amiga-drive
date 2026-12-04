// sdcard.cpp - see sdcard.h.
//
// The bus is SPI2_HOST on the IO_MUX pins (no GPIO matrix), so the clock can reach 40 MHz. The
// test card (SL16G SDHC) doesn't enter high-speed mode over SPI, so asking for 40 MHz leaves it
// at 20; with sd.mhz = 40 the clock is set to 40 MHz after mounting anyway (outside the SD
// specification; `sd test` passes at it on this module and card, see docs/TEST_PLAN.md).
//
// Data buffers: the SD driver moves data by DMA. Reads and writes into PSRAM buffers (the image
// copies, FATFS's caches) go through a temporary 8 KB DMA buffer in internal RAM that the driver
// allocates per transfer (halving it when RAM is short), so no internal RAM is held while idle.
#include "sdcard.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <vector>

#include "AdfFormat.h"
#include "StoragePaths.h"
#include "app.h"
#include "console.h"
#include "ff.h"  // before diskio_sdmmc.h, which needs its types
#include "diskio_sdmmc.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_private/esp_gpio_reserve.h"
#include "esp_vfs_fat.h"
#include "freertos/queue.h"
#include "pins.h"
#include "sd_protocol_defs.h"
#include "sdmmc_cmd.h"
#include "settings_nvs.h"
#include "web_ws.h"
#include "webui.h"

namespace sdcard {

namespace {

using std::string;

constexpr uint32_t POLL_MS = 2000;   // status poll of a mounted card
constexpr uint32_t RETRY_MS = 3000;  // mount attempt while none is mounted
constexpr const char *FOLDERS[] = {"images", "labels", "trash", "backups"};

// ------------------------------------------------------------------ state (under mtx)
SemaphoreHandle_t mtx;
struct Lock {
  Lock() { xSemaphoreTake(mtx, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mtx); }
};

sdmmc_card_t *card = nullptr;  // the mounted card (SD task, or under mtx)
Info st;                       // published state
bool closing = false;          // being unmounted or formatted: Busy refuses
int busyCount = 0;
std::atomic<bool> usable{false};
std::atomic<bool> freeDirty{false};
std::vector<std::function<void(Event, uint64_t, bool)>> listeners;

// Simulated removal (console `sd simulate`, for tests without pulling the card): `remove` makes
// file operations and status polls fail at once, as a pulled card does, and the card counts as
// out (no mounting) until `back` or `off`; with `other`, cards mounted afterwards get a different
// id (as if another card went in) until `off`.
std::atomic<bool> simRemove{false};
std::atomic<bool> simOut{false};
std::atomic<bool> simOther{false};
// A slow card (console `sd simulate busy <ms>`): the card looks busy for this long after each
// 512-byte block written to it. 0: off. The SPI wrapper below does it.
constexpr uint32_t SIM_BUSY_MAX = 100;
std::atomic<uint32_t> simBusyMs{0};

int wantKhz() {
  const int m = (int)settings::registry().getInt("sd.mhz");
  return m == 10 ? 10000 : m == 20 ? 20000 : 40000;
}

// ------------------------------------------------------------------ requests to the SD task
enum class Kind { Eject, Mount, Format, Speed, Test, Clock, Folders };
struct Req {
  Kind kind;
  uint32_t arg = 0;
  SemaphoreHandle_t done = nullptr;  // nullptr: nobody waits (the task deletes the request)
  bool ok = false;
  string msg;
  Speed speed;
};
QueueHandle_t reqs;
TaskHandle_t task = nullptr;

bool ask(Req &r, uint32_t timeoutMs) {
  r.done = xSemaphoreCreateBinary();
  Req *p = &r;
  if (!task || !reqs || xQueueSend(reqs, &p, pdMS_TO_TICKS(1000)) != pdTRUE) {
    vSemaphoreDelete(r.done);
    r.msg = "The SD card driver isn't running.";
    return false;
  }
  if (xSemaphoreTake(r.done, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
    // The task still owns r: wait for it, however long it takes, so it doesn't write into a
    // request that has gone.
    xSemaphoreTake(r.done, portMAX_DELAY);
  }
  vSemaphoreDelete(r.done);
  return r.ok;
}

// ------------------------------------------------------------------ mounting (SD task)
void emit(Event e, uint64_t id, bool removed) {
  for (auto &fn : listeners) fn(e, id, removed);
}

void silenceDriverLogs() {
  // A mount attempt every 3 s with no card in would fill the log; the drive logs state changes
  // itself, in plain language.
  for (const char *tag : {"sdmmc_common", "sdmmc_init", "sdmmc_sd", "sdmmc_cmd", "sdspi_host", "sdspi_transaction",
                          "vfs_fat_sdmmc", "vfs_fat", "diskio_sdmmc"})
    esp_log_level_set(tag, ESP_LOG_NONE);
  // The SD driver configures CS (a plain GPIO) as an output at every mount attempt and back to an
  // input when it lets the card go, inside esp_vfs_fat_sdspi_mount() too; the GPIO driver warns
  // "conflict found for GPIO[10]" each time the reserved pin changes. Harmless, but it would
  // repeat every 3 s with no card in. Errors still show.
  esp_log_level_set("gpio", ESP_LOG_ERROR);
}

// Hands CS's reservation back before the SD driver configures the pin again (see above).
void freeCs() { esp_gpio_revoke(BIT64(pins::SD_CS)); }

uint64_t idOf(const sdmmc_card_t *c) {
  uint64_t id = ((uint64_t)(uint32_t)c->cid.serial << 32) | (uint32_t)c->csd.capacity;
  if (simOther) id ^= 0x5A5A5A5A00000000ull;
  return id;
}

// File system type and space, after mounting. Card mounted, Busy not needed (the SD task).
void readSpace() {
  if (!card) return;
  const BYTE pdrv = ff_diskio_get_pdrv_card(card);
  char drv[3] = {(char)('0' + pdrv), ':', 0};
  FATFS *fs = nullptr;
  DWORD freeClusters = 0;
  if (f_getfree(drv, &freeClusters, &fs) != FR_OK || !fs) return;
  const uint64_t cluster = (uint64_t)fs->csize * card->csd.sector_size;
  Lock l;
  st.fs = fs->fs_type == FS_FAT32 ? "FAT32" : fs->fs_type == FS_FAT16 ? "FAT16" : fs->fs_type == FS_FAT12 ? "FAT12" : "?";
  st.totalB = (uint64_t)(fs->n_fatent - 2) * cluster;
  st.freeB = (uint64_t)freeClusters * cluster;
}

// Creates <root>/images, labels, trash and backups.
void makeFolders() {
  const string r = string(MOUNT) + root();
  mkdir(r.c_str(), 0775);
  for (const char *f : FOLDERS) mkdir((r + "/" + f).c_str(), 0775);
}

// A card that answers but has no FAT file system: what is on it? Reads the first sector, and
// the first partition's, through a card initialised just for this. "" if it can't tell.
string probeWhy(sdmmc_host_t host, const sdspi_device_config_t &slot) {
  freeCs();
  sdspi_dev_handle_t h;
  if (sdspi_host_init_device(&slot, &h) != ESP_OK) return "";
  host.slot = h;
  string why;
  sdmmc_card_t *c = (sdmmc_card_t *)calloc(1, sizeof(sdmmc_card_t));
  uint8_t *b = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  if (c && b && sdmmc_card_init(&host, c) == ESP_OK && sdmmc_read_sectors(c, b, 0, 1) == ESP_OK) {
    auto fsName = [](const uint8_t *s) -> string {
      if (!memcmp(s + 3, "EXFAT   ", 8)) return "exFAT";
      if (!memcmp(s + 3, "NTFS    ", 8)) return "NTFS";
      return "";
    };
    string fs = fsName(b);
    if (fs.empty() && b[510] == 0x55 && b[511] == 0xAA) {
      const uint32_t lba = b[454] | b[455] << 8 | b[456] << 16 | (uint32_t)b[457] << 24;
      if (lba && sdmmc_read_sectors(c, b, lba, 1) == ESP_OK) fs = fsName(b);
    }
    why = fs == "exFAT" ? "This card uses exFAT. The drive needs FAT32: use Format card here (it erases the card), or format it as FAT32 on a PC."
          : !fs.empty() ? "This card uses " + fs + ". The drive needs FAT32: use Format card here (it erases the card), or format it as FAT32 on a PC."
                        : "The card has no FAT32 file system the drive can read. Use Format card here (it erases the card), or format it as FAT32 on a PC.";
  }
  heap_caps_free(b);
  free(c);
  sdspi_host_remove_device(h);
  return why;
}

// Mounts the card. quiet: no log line when there's no card (the 3 s retries).
bool mountCard(bool formatIfFails, bool quiet) {
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI2_HOST;
  const int khz = wantKhz();
  host.max_freq_khz = khz >= 20000 ? SDMMC_FREQ_DEFAULT : khz;  // 20 MHz: all the card agrees to over SPI
  sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
  slot.gpio_cs = pins::SD_CS;
  slot.host_id = SPI2_HOST;
  esp_vfs_fat_mount_config_t mc = VFS_FAT_MOUNT_DEFAULT_CONFIG();
  mc.format_if_mount_failed = formatIfFails;
  mc.max_files = 8;
  mc.allocation_unit_size = 32 * 1024;
  sdmmc_card_t *c = nullptr;
  const uint32_t t0 = millis();
  freeCs();
  const esp_err_t e = simOut ? ESP_ERR_TIMEOUT : esp_vfs_fat_sdspi_mount(MOUNT, &host, &slot, &mc, &c);
  if (e != ESP_OK) {
    // ESP_FAIL: the card answered, but has no usable file system. Anything else: no card (or
    // wiring, power).
    const bool there = e == ESP_FAIL;
    string why = there ? probeWhy(host, slot) : "";
    if (there && why.empty()) why = "The card couldn't be read. Try it in a PC, or format it.";
    bool changed;
    {
      Lock l;
      changed = st.present != there || st.error != why;
      st.present = there;
      st.mounted = false;
      st.error = why;
    }
    if (changed && there) CONSOLE.printf("sd: card found, but not usable: %s\n", why.c_str());
    webui::setCapability("sd", there);
    if (!quiet && !there) CONSOLE.printf("sd: no card (%s, %lu ms)\n", esp_err_to_name(e), (unsigned long)(millis() - t0));
    return false;
  }
  bool forced = false;
  if (khz > 20000 && c->real_freq_khz < khz) {
    // Out of the SD specification: the card didn't agree to high-speed mode (see the top).
    if (sdspi_host_set_card_clk(c->host.slot, khz) == ESP_OK) {
      sdspi_host_get_real_freq(c->host.slot, &c->real_freq_khz);
      forced = true;
    }
  }
  {
    Lock l;
    card = c;
    st.present = true;
    st.mounted = true;
    st.ejected = false;
    st.error.clear();
    st.type = storepath::cardType((c->ocr & SD_OCR_SDHC_CAP) != 0, (uint64_t)c->csd.capacity * c->csd.sector_size);
    st.name.assign(c->cid.name, strnlen(c->cid.name, sizeof c->cid.name));
    st.cardB = (uint64_t)c->csd.capacity * c->csd.sector_size;
    st.khz = c->real_freq_khz;
    st.forced = forced;
    st.cardId = idOf(c);
    st.mounts++;
    closing = false;
  }
  makeFolders();
  readSpace();
  usable = true;
  webui::setCapability("sd", true);
  const Info i = info();
  CONSOLE.printf("sd: %s card \"%s\" mounted: %s, %.1f GB, %.1f GB free, SPI %d kHz%s, in %lu ms\n", i.type.c_str(),
                 i.name.c_str(), i.fs.c_str(), i.totalB / 1e9, i.freeB / 1e9, i.khz, forced ? " (forced)" : "",
                 (unsigned long)(millis() - t0));
  emit(Event::Mounted, i.cardId, false);
  return true;
}

// Stops new file operations and waits for running ones to finish (up to 10 s).
void quiesce() {
  {
    Lock l;
    closing = true;
  }
  usable = false;
  const uint32_t t0 = millis();
  for (;;) {
    {
      Lock l;
      if (busyCount == 0) return;
    }
    if (millis() - t0 > 10000) {
      CONSOLE.println("  ! sd: file operations still running after 10 s; going on anyway");
      return;
    }
    delay(20);
  }
}

// Unmounts. Listeners close their files first: on a deliberate unmount they may still save to
// the card; when it was pulled out, file operations already fail (Busy refuses).
void unmountCard(bool removed, bool ejected) {
  uint64_t id;
  {
    Lock l;
    if (!card) return;
    if (removed) closing = true;
    id = st.cardId;
  }
  if (removed) usable = false;
  emit(Event::Unmounting, id, removed);
  quiesce();
  sdmmc_card_t *c;
  {
    Lock l;
    c = card;
    card = nullptr;
  }
  esp_vfs_fat_sdcard_unmount(MOUNT, c);
  {
    Lock l;
    closing = false;
    st.mounted = false;
    st.present = !removed;
    st.ejected = ejected;
    st.freeB = st.totalB = 0;
    st.fs.clear();
    if (removed) st.removals++;
  }
  simRemove = false;
  webui::setCapability("sd", !removed);
  CONSOLE.println(removed ? "sd: the card was taken out" : ejected ? "sd: unmounted; the card can be taken out" : "sd: unmounted");
  emit(Event::Unmounted, id, removed);
}

// While ejected: is the card still there? (A card init without mounting.)
bool probePresent() {
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI2_HOST;
  sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
  slot.gpio_cs = pins::SD_CS;
  slot.host_id = SPI2_HOST;
  freeCs();
  sdspi_dev_handle_t h;
  if (sdspi_host_init_device(&slot, &h) != ESP_OK) return false;
  host.slot = h;
  sdmmc_card_t c = {};
  const bool ok = sdmmc_card_init(&host, &c) == ESP_OK;
  sdspi_host_remove_device(h);
  return ok;
}

// ------------------------------------------------------------------ speed test (SD task)
// Deterministic pseudo-random block contents (xorshift32 seeded by the block number).
void fillBlock(uint8_t *b, size_t n, uint32_t block) {
  uint32_t x = block * 2654435761u + 0x9E3779B9u;
  if (!x) x = 1;
  for (size_t i = 0; i + 4 <= n; i += 4) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    memcpy(b + i, &x, 4);
  }
}

Speed runSpeed(uint32_t bytes, bool verbose) {
  Speed s;
  constexpr uint32_t BLOCK = 32 * 1024;
  bytes = (bytes + BLOCK - 1) / BLOCK * BLOCK;
  s.bytes = bytes;
  Busy busy;
  if (!busy) {
    s.error = notIn();
    return s;
  }
  {
    Lock l;
    if (st.freeB < (uint64_t)bytes + 1024 * 1024) {
      s.error = "There isn't enough free space on the card for the test.";
      return s;
    }
  }
  const string path = string(MOUNT) + root() + "/.speedtest";
  const uint32_t blocks = bytes / BLOCK;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  std::vector<uint32_t> crcs;
  crcs.reserve(blocks);
  if (!buf) {
    s.error = "Out of memory.";
    return s;
  }
  int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  int64_t t0 = esp_timer_get_time();
  int64_t genUs = 0;
  bool ok = fd >= 0;
  if (!ok) s.error = "The test file couldn't be created on the card.";
  for (uint32_t k = 0; ok && k < blocks; k++) {
    const int64_t g0 = esp_timer_get_time();
    fillBlock(buf, BLOCK, k);
    crcs.push_back(adffmt::crc32(buf, BLOCK, 0));
    genUs += esp_timer_get_time() - g0;
    if (write(fd, buf, BLOCK) != (ssize_t)BLOCK) {
      ok = false;
      s.error = "Writing failed at " + std::to_string((uint64_t)k * BLOCK / (1024 * 1024)) + " MB.";
    }
    if (verbose && k && k % 2048 == 0) CONSOLE.printf("sd test: %lu MB written\n", (unsigned long)((uint64_t)k * BLOCK >> 20));
  }
  if (fd >= 0 && (fsync(fd) != 0 || close(fd) != 0) && ok) {
    ok = false;
    s.error = "Saving the test file failed.";
  }
  const double wS = (esp_timer_get_time() - t0 - genUs) / 1e6;
  if (ok) {
    fd = open(path.c_str(), O_RDONLY);
    t0 = esp_timer_get_time();
    int64_t crcUs = 0;
    ok = fd >= 0;
    if (!ok) s.error = "The test file couldn't be opened again.";
    for (uint32_t k = 0; ok && k < blocks; k++) {
      if (read(fd, buf, BLOCK) != (ssize_t)BLOCK) {
        ok = false;
        s.error = "Reading failed at " + std::to_string((uint64_t)k * BLOCK / (1024 * 1024)) + " MB.";
        break;
      }
      const int64_t c0 = esp_timer_get_time();
      const uint32_t crc = adffmt::crc32(buf, BLOCK, 0);
      crcUs += esp_timer_get_time() - c0;
      if (crc != crcs[k]) {
        ok = false;
        char b[120];
        snprintf(b, sizeof b, "The data read back differs, first in block %lu (byte %llu).", (unsigned long)k,
                 (unsigned long long)k * BLOCK);
        s.error = b;
      }
      if (verbose && k && k % 2048 == 0) CONSOLE.printf("sd test: %lu MB read and checked\n", (unsigned long)((uint64_t)k * BLOCK >> 20));
    }
    if (fd >= 0) close(fd);
    const double rS = (esp_timer_get_time() - t0 - crcUs) / 1e6;
    if (ok) s.readMBs = bytes / 1048576.0 / rS;
  }
  unlink(path.c_str());
  heap_caps_free(buf);
  freeDirty = true;
  if (ok) s.writeMBs = bytes / 1048576.0 / wS;
  s.ok = ok;
  return s;
}

// ------------------------------------------------------------------ the SD task
void handle(Req &r) {
  switch (r.kind) {
    case Kind::Eject: {
      if (!card) {
        r.ok = false;
        r.msg = notIn();
        break;
      }
      unmountCard(false, true);
      r.ok = true;
      r.msg = "You can take the SD card out now.";
      break;
    }
    case Kind::Mount: {
      if (card) {
        r.ok = true;
        r.msg = "The SD card is already in use.";
        break;
      }
      {
        Lock l;
        st.ejected = false;
      }
      r.ok = mountCard(false, false);
      r.msg = r.ok ? "The SD card is ready." : info().error.empty() ? string(notIn()) : info().error;
      break;
    }
    case Kind::Format: {
      const uint32_t t0 = millis();
      CONSOLE.println("sd: formatting the card (FAT32)...");
      if (card) {
        const uint64_t id = cardId();
        emit(Event::Unmounting, id, false);
        quiesce();
        esp_vfs_fat_mount_config_t mc = VFS_FAT_MOUNT_DEFAULT_CONFIG();
        mc.max_files = 8;
        mc.allocation_unit_size = 32 * 1024;
        const esp_err_t e = esp_vfs_fat_sdcard_format_cfg(MOUNT, card, &mc);
        if (e != ESP_OK) {
          // The format failed and may have unmounted the card: start from scratch.
          esp_vfs_fat_sdcard_unmount(MOUNT, card);  // an error here just means it already was
          {
            Lock l;
            card = nullptr;
            closing = false;
            st.mounted = false;
          }
          r.ok = false;
          r.msg = string("Formatting failed (") + esp_err_to_name(e) + "). Try again, or format the card on a PC.";
          emit(Event::Unmounted, id, false);
          mountCard(false, true);
          break;
        }
        {
          Lock l;
          closing = false;
        }
        makeFolders();
        readSpace();
        usable = true;
        emit(Event::Mounted, id, false);
        r.ok = true;
      } else {
        {
          Lock l;
          if (!st.present) {
            r.ok = false;
            r.msg = notIn();
            break;
          }
          st.ejected = false;
        }
        r.ok = mountCard(true, false);
        if (!r.ok) r.msg = "The card couldn't be formatted. Try it in a PC.";
      }
      if (r.ok) {
        char b[120];
        snprintf(b, sizeof b, "The SD card is formatted (FAT32, %.1f GB free) in %lu s.", info().freeB / 1e9,
                 (unsigned long)((millis() - t0 + 500) / 1000));
        r.msg = b;
        CONSOLE.printf("sd: %s\n", b);
      }
      break;
    }
    case Kind::Speed:
      r.speed = runSpeed(r.arg, false);
      r.ok = r.speed.ok;
      r.msg = r.speed.error;
      break;
    case Kind::Test: {
      CONSOLE.printf("sd test: %lu MB at %d kHz...\n", (unsigned long)(r.arg >> 20), info().khz);
      const Speed s = runSpeed(r.arg, true);
      if (s.ok)
        CONSOLE.printf("sd test: PASS  %lu MB at %d kHz: write %.2f MB/s, read %.2f MB/s, every block's CRC32 matches\n",
                       (unsigned long)(s.bytes >> 20), info().khz, s.writeMBs, s.readMBs);
      else
        CONSOLE.printf("sd test: FAIL  %s\n", s.error.c_str());
      r.ok = s.ok;
      break;
    }
    case Kind::Clock: {
      if (card) {
        const int khz = wantKhz();
        // 10 or 20 MHz the card agreed to at mount; anything above is forced (see the top).
        if (sdspi_host_set_card_clk(card->host.slot, khz) == ESP_OK) sdspi_host_get_real_freq(card->host.slot, &card->real_freq_khz);
        Lock l;
        st.khz = card->real_freq_khz;
        st.forced = khz > 20000;
      }
      r.ok = true;
      break;
    }
    case Kind::Folders:
      if (card) makeFolders();
      r.ok = true;
      break;
  }
}

void sdTask(void *) {
  storepath::Presence presence;
  uint32_t lastPoll = millis(), lastTry = millis();
  for (;;) {
    Req *r = nullptr;
    if (xQueueReceive(reqs, &r, pdMS_TO_TICKS(250)) == pdTRUE && r) {
      handle(*r);
      if (r->done) xSemaphoreGive(r->done);
      else delete r;
      continue;
    }
    const uint32_t now = millis();
    if (card) {
      if (freeDirty.exchange(false)) {
        Busy b;
        if (b) readSpace();
      }
      if (now - lastPoll < POLL_MS) continue;
      lastPoll = now;
      bool skipped = true, ok = true;
      {
        Lock l;
        if (busyCount == 0) {  // never in the middle of another task's file operation
          skipped = false;
          ok = !simRemove && sdmmc_get_status(card) == ESP_OK;
        }
      }
      if (!skipped && presence.poll(ok)) {
        presence.reset();
        unmountCard(true, false);
        lastTry = millis();
      }
    } else {
      if (now - lastTry < RETRY_MS) continue;
      lastTry = now;
      bool ejected;
      {
        Lock l;
        ejected = st.ejected;
      }
      if (ejected) {
        // Stays unmounted until the card has been taken out (then the next one mounts).
        if (!probePresent()) {
          Lock l;
          st.ejected = false;
          st.present = false;
          CONSOLE.println("sd: the card was taken out");
        }
        continue;
      }
      mountCard(false, true);
    }
  }
}

// ------------------------------------------------------------------ console
using console::Args;
using console::Out;

void printInfo(Out &out) {
  const Info i = info();
  if (i.mounted)
    out.printf("sd: %s \"%s\", %s, card %.2f GB, file system %.2f GB, %.2f GB free; SPI %d kHz%s; folder sd:%s\n",
               i.type.c_str(), i.name.c_str(), i.fs.c_str(), i.cardB / 1e9, i.totalB / 1e9, i.freeB / 1e9, i.khz,
               i.forced ? " (forced: the card agreed to 20 MHz)" : "", root().c_str());
  else if (i.ejected)
    out.println("sd: unmounted (Safely remove): take the card out, or `sd mount` to use it again");
  else if (i.present)
    out.printf("sd: a card is in, but it can't be used: %s\n", i.error.c_str());
  else
    out.println("sd: no card");
  out.printf("sd: mounted %lu time(s), taken out %lu time(s) since boot; card id %016llx\n", (unsigned long)i.mounts,
             (unsigned long)i.removals, (unsigned long long)i.cardId);
}

bool cmdSd(const Args &a, Out &out) {
  const string &w = a[1];
  std::string msg;
  if (w.empty()) {
    printInfo(out);
    return true;
  }
  if (w == "test") {
    const long mb = a[2].empty() ? 256 : atol(a[2].c_str());
    if (mb < 1 || mb > 4096) return false;
    if (!mounted()) {
      out.printf("  ! %s\n", notIn());
      return true;
    }
    Req *r = new Req;
    r->kind = Kind::Test;
    r->arg = (uint32_t)mb << 20;
    if (xQueueSend(reqs, &r, 0) != pdTRUE) {
      delete r;
      out.println("  ! the SD task is busy; try again");
      return true;
    }
    out.printf("sd test: %ld MB started; progress and the result follow in the log (about %ld s)\n", mb, mb * 3 / 2);
    return true;
  }
  if (w == "speed") {
    const Speed s = speedTest(4u << 20);
    if (s.ok) out.printf("sd: 4 MB: write %.2f MB/s, read %.2f MB/s\n", s.writeMBs, s.readMBs);
    else out.printf("  ! %s\n", s.error.c_str());
    return true;
  }
  if (w == "eject") {
    eject(&msg);
    out.printf("  %s\n", msg.c_str());
    return true;
  }
  if (w == "mount") {
    mountNow(&msg);
    out.printf("  %s\n", msg.c_str());
    return true;
  }
  if (w == "format") {
    if (a[2] != "FORMAT") {
      out.println("  type `sd format FORMAT` to erase the card and format it as FAT32");
      return true;
    }
    format(&msg);
    out.printf("  %s\n", msg.c_str());
    return true;
  }
  if (w == "simulate") {
    if (a[2] == "remove") {
      simRemove = simOut = true;
      out.println("  the card now acts as if taken out (file operations and status polls fail) until `sd simulate back`");
    } else if (a[2] == "other") {
      simOther = true;
      out.println("  cards mounted from now on get a different id, as if another card went in (`sd simulate off` ends it)");
    } else if (a[2] == "back") {
      simRemove = simOut = false;
      out.printf("  the card goes back in (found within 3 s)%s\n", simOther ? ", as another card" : "");
    } else if (a[2] == "busy") {
      const long ms = atol(a[3].c_str());
      if (ms < 1 || ms > (long)SIM_BUSY_MAX) return false;
      simBusyMs = (uint32_t)ms;
      out.printf("  the card now looks busy for %ld ms after each 512-byte block written, until `sd simulate off`\n", ms);
    } else if (a[2] == "off") {
      simBusyMs = 0;
      simRemove = simOut = simOther = false;
      out.println("  simulation off: the card is found again within 3 s");
    } else {
      return false;
    }
    return true;
  }
  return false;
}

void registerSettings() {
  settings::Registry &r = settings::registry();
  r.addGroup({"storage", "Storage", "Where new disk images go, and the SD card.", "sd", 20});
  settings::Def d;
  d.key = "sd.mhz";
  d.group = "storage";
  d.label = "SD card speed";
  d.tip = "How fast the drive talks to the SD card. Choose a lower speed if the card gives errors.";
  d.type = settings::Type::Enum;
  d.def = "40";
  d.options = {{"10", "10 MHz", "Slow and safe, for long or loose wiring."},
               {"20", "20 MHz", "The speed SD cards agree to over this connection."},
               {"40", "40 MHz", "About 40 % faster. Tested with the drive's own card."}};
  d.advanced = true;
  d.order = 10;
  r.add(d);
  r.onChange("sd.mhz", [](const settings::Def &, const std::string &) {
    if (!task) return;
    Req *q = new Req;
    q->kind = Kind::Clock;
    if (xQueueSend(reqs, &q, 0) != pdTRUE) delete q;
  });

  d = settings::Def();
  d.key = "sd.root";
  d.group = "storage";
  d.label = "Folder on the SD card";
  d.tip = "The folder on the SD card that holds the drive's disk images, labels, Trashcan and backups.";
  d.type = settings::Type::String;
  d.def = "/amiga";
  d.minLen = 2;
  d.maxLen = 48;
  d.pattern = "A-Za-z0-9_./ -";
  d.check = [](std::string &v, std::string *err) {
    const std::string why = storepath::checkUserPath(v, false);
    if (!why.empty()) *err = "The folder must be like /amiga: " + why;
    return why.empty();
  };
  d.advanced = true;
  d.order = 11;
  r.add(d);
  r.onChange("sd.root", [](const settings::Def &, const std::string &) {
    if (!task) return;
    Req *q = new Req;
    q->kind = Kind::Folders;
    if (xQueueSend(reqs, &q, 0) != pdTRUE) delete q;
  });
}

void sdState(JsonObject o) {
  const Info i = info();
  o["present"] = i.present;
  o["mounted"] = i.mounted;
  o["ejected"] = i.ejected;
  o["type"] = i.type;
  o["name"] = i.name;
  o["fs"] = i.fs;
  o["sizeMB"] = (uint32_t)(i.totalB >> 20);
  o["freeMB"] = (uint32_t)(i.freeB >> 20);
  o["cardMB"] = (uint32_t)(i.cardB >> 20);
  o["mhz"] = i.khz / 1000;
  o["forced"] = i.forced;
  o["error"] = i.error;
}

}  // namespace

// ------------------------------------------------------------------ the card's busy signal
// After each block written, the card holds its data line low until it is ready for more. ESP-IDF's
// sdspi driver (poll_busy) waits by reading one byte at a time, always with the polling SPI call,
// which never gives up the CPU: a slow card stopped the main loop (LEDs, button, touch) and the idle
// task for as long as a web upload took. The linker sends every spi_device_polling_transmit here
// (--wrap, main/CMakeLists.txt), and once a wait has lasted BUSY_SPIN_US, the waiting task sleeps a
// tick between checks. Shorter waits still spin, so a fast card loses no speed. The RFID reader's
// calls pass straight through.
constexpr int64_t BUSY_SPIN_US = 1000;
extern "C" esp_err_t __real_spi_device_polling_transmit(spi_device_handle_t dev, spi_transaction_t *t);
extern "C" esp_err_t __wrap_spi_device_polling_transmit(spi_device_handle_t dev, spi_transaction_t *t) {
  // Only poll_busy sends one byte with this flag alone. The driver holds the card's bus while it
  // waits, so one task at a time uses the statics below.
  const bool poll = t->flags == SPI_TRANS_USE_RXDATA && t->length == 8;
  // A block's CRC and the card's reply to it: the wait for that block follows.
  const bool blockEnd = t->flags == (SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA) && t->length == 24;
  static std::atomic<spi_device_handle_t> cardDev{nullptr};
  static int64_t simUntil = 0;
  static int64_t waitFrom = 0;  // when the card's current wait began; 0 = not waiting
  if (poll) cardDev = dev;
  const esp_err_t e = __real_spi_device_polling_transmit(dev, t);
  if (dev != cardDev || e != ESP_OK) return e;
  if (blockEnd) simUntil = esp_timer_get_time() + simBusyMs.load() * 1000;
  else if (poll && esp_timer_get_time() < simUntil) t->rx_data[0] = 0;
  if (!poll || t->rx_data[0] != 0) {  // any other transfer, or the card is ready
    waitFrom = 0;
  } else if (!waitFrom) {
    waitFrom = esp_timer_get_time();
  } else if (esp_timer_get_time() - waitFrom > BUSY_SPIN_US) {
    vTaskDelay(1);  // the transfer is over, and the driver checks its timeout against the clock
  }
  return e;
}

// ------------------------------------------------------------------ public
Busy::Busy() {
  Lock l;
  ok_ = card != nullptr && !closing && !simRemove;
  if (ok_) busyCount++;
}
Busy::~Busy() {
  if (!ok_) return;
  Lock l;
  busyCount--;
}

const char *notIn() { return "The SD card isn't in."; }

bool mounted() { return usable; }

Info info() {
  Lock l;
  return st;
}

uint64_t cardId() {
  Lock l;
  return card ? st.cardId : 0;
}

string root() {
  string r = settings::registry().get("sd.root");
  if (r.empty() || r[0] != '/') r = "/amiga";
  return r;
}

string folder(const char *sub) { return "sd:" + root() + "/" + sub; }

void noteWritten() { freeDirty = true; }

void onEvent(std::function<void(Event, uint64_t, bool)> fn) { listeners.push_back(std::move(fn)); }

bool eject(string *msg) {
  Req r;
  r.kind = Kind::Eject;
  const bool ok = ask(r, 30000);
  if (msg) *msg = r.msg;
  return ok;
}

bool mountNow(string *msg) {
  Req r;
  r.kind = Kind::Mount;
  const bool ok = ask(r, 30000);
  if (msg) *msg = r.msg;
  return ok;
}

bool format(string *msg) {
  Req r;
  r.kind = Kind::Format;
  const bool ok = ask(r, 120000);
  if (msg) *msg = r.msg;
  return ok;
}

Speed speedTest(uint32_t bytes) {
  Req r;
  r.kind = Kind::Speed;
  r.arg = bytes;
  if (!ask(r, 120000) && r.speed.error.empty()) r.speed.error = r.msg;
  return r.speed;
}

void begin() {
  mtx = xSemaphoreCreateMutex();
  reqs = xQueueCreate(4, sizeof(Req *));
  registerSettings();
  silenceDriverLogs();
  spi_bus_config_t bus = {};
  bus.mosi_io_num = pins::SD_MOSI;
  bus.miso_io_num = pins::SD_MISO;
  bus.sclk_io_num = pins::SD_SCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = 4096;
  gpio_set_pull_mode(pins::SD_MISO, GPIO_PULLUP_ONLY);
  pins::claimSd();
  const esp_err_t e = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
  if (e != ESP_OK) {
    CONSOLE.printf("  ! sd: SPI bus: %s; the SD card can't be used\n", esp_err_to_name(e));
  } else if (!mountCard(false, false)) {
    // No log flood: later attempts are quiet. The state says what's wrong.
  }
  console::add({"sd", "[test [MB]|speed|eject|mount|format FORMAT|simulate remove|back|other|busy <ms>|off]",
                "SD card: state; read/write test (default 256 MB, runs in the background); 4 MB speed; "
                "safely remove; mount again; format (erases it); simulate a removal, another card or a slow one",
                "The SD card: what's on it and how fast it is.", "storage", console::SLOW, cmdSd});
  state::provide("sd", sdState, 500);
}

void start() {
  if (task) return;
  // The stack can be in PSRAM: this task never writes to flash.
  xTaskCreatePinnedToCoreWithCaps(sdTask, "sd", 6144, nullptr, 1, &task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

}  // namespace sdcard
