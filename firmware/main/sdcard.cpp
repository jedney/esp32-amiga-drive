// sdcard.cpp - see sdcard.h.
//
// The bus is the ESP32-S3's SDMMC host in 4-bit SD mode (pins through the GPIO matrix, main/pins.h).
// At sd.mhz = 40 the driver asks for high speed (CMD6) and the card agrees or stays at 20 MHz: both
// are inside the SD specification. The card-detect pin is read as a plain input: the card is
// mounted when it goes in and dropped when it comes out; CMD13 polls catch a card that stops
// answering while it is still in.
//
// Data buffers: the SDMMC host moves data by DMA, from internal RAM or, when cache-aligned, from
// PSRAM. Other buffers go through a temporary internal DMA buffer of up to 8 KB that the driver
// allocates per transfer, so no internal RAM is held while idle.
#include "sdcard.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <vector>

#include "AdfFormat.h"
#include "StoragePaths.h"
#include "app.h"
#include "console.h"
#include "ff.h"  // before diskio_sdmmc.h, which needs its types
#include "diskio_sdmmc.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "soc/sdmmc_struct.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/queue.h"
#include "pins.h"
#include "sd_bench.h"
#include "sd_protocol_defs.h"
#include "sdmmc_cmd.h"
#include "settings_nvs.h"
#include "web_ws.h"
#include "webui.h"

namespace sdcard {

namespace {

using std::string;

constexpr uint32_t POLL_MS = 2000;     // status poll (CMD13) of a mounted card
constexpr uint32_t RETRY_MS = 3000;    // mount attempt while a card that doesn't answer is in
constexpr uint32_t DET_SETTLE_MS = 100;  // the card-detect pin must hold a new level this long
// Just put in: the switch closes before the contacts are all seated, so the first attempts may
// fail. Retried this often, without a log line, for INSERT_GRACE_MS (0.163: the first attempt
// failed on most insertions, and the card mounted 3 s later at the next retry).
constexpr uint32_t INSERT_RETRY_MS = 250;
constexpr uint32_t INSERT_GRACE_MS = 3000;
constexpr uint32_t TICK_MS = 50;       // the SD task's loop: requests, card detect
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
// file operations fail at once and the card-detect pin read as "no card", as a pulled card does,
// until `back` or `off`; with `other`, cards mounted afterwards get a different id (as if another
// card went in) until `off`.
std::atomic<bool> simRemove{false};
std::atomic<bool> simOut{false};
std::atomic<bool> simOther{false};
// A slow card (console `sd simulate busy <ms>`): the card looks busy for this long after each
// write command. 0: off. The wrappers at the end do it (the driver gives up after 5 s).
constexpr uint32_t SIM_BUSY_MAX = 1000;
std::atomic<uint32_t> simBusyMs{0};
// sd.bufKB, in sectors: the SDMMC host can't DMA to or from PSRAM on the S3, so the driver copies
// PSRAM transfers (images, FATFS's buffers) through a temporary internal buffer of this size,
// allocated per transfer (smaller if RAM is short). IDF's default is 8 KB; each chunk is one card
// command. Read by the driver at every transfer.
std::atomic<uint32_t> bounceSectors{64};

int wantKhz() {
  const int m = (int)settings::registry().getInt("sd.mhz");
  return m == 10 ? 10000 : m == 20 ? SDMMC_FREQ_DEFAULT : SDMMC_FREQ_HIGHSPEED;
}

// The card-detect pin (high = a card is in), or a simulated removal.
bool cardIn() { return !simOut && gpio_get_level(pins::SD_DET) == 1; }

// Card detect: a plain input with the internal pull-up. The board's switch ties DET to GND with no
// card and opens when one is in; the 4.7 kΩ pull-up Adafruit describes for a 4682 wasn't there on
// the bench board (0.153: DET floated with a card in), so the pull-up makes an open switch read
// "a card is in". A disconnected DET wire reads the same: the drive then retries the mount every 3 s.
// At boot, and again after `sd probe` (which changes the pull and tries the pin as D2).
void configDet() {
  gpio_config_t det = {};
  det.pin_bit_mask = 1ULL << pins::SD_DET;
  det.mode = GPIO_MODE_INPUT;
  det.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&det);
}

// The last mount failed although the card answered (no usable file system): no more attempts
// until the card goes in again, `sd mount` or a format. SD task only.
bool unusable = false;

// ------------------------------------------------------------------ requests to the SD task
enum class Kind { Eject, Mount, Format, Speed, Test, Bench, Clock, Folders, Probe, Tune };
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

// The SD driver's own log lines. Quiet while mounting (a card that doesn't answer is retried every
// 3 s, and the drive says what's wrong in plain language); errors only otherwise, so failed
// transfers (CRC errors, timeouts) still show.
void quietDriver(bool quiet) {
  for (const char *tag : {"sdmmc_common", "sdmmc_init", "sdmmc_sd", "sdmmc_cmd", "sdmmc_req", "sdmmc_periph", "SD_HOST",
                          "SD_TRANS", "vfs_fat_sdmmc", "vfs_fat", "diskio_sdmmc"})
    esp_log_level_set(tag, quiet ? ESP_LOG_NONE : ESP_LOG_ERROR);
}

// The host and slot settings for the card (main/pins.h). No internal pull-ups: the board has its
// own, and the ESP's are too weak for SD mode.
sdmmc_host_t hostConfig(int khz) {
  sdmmc_host_t host = SDMMC_HOST_DEFAULT();
  host.max_freq_khz = khz;
  host.unaligned_multi_block_rw_max_chunk_size = bounceSectors;
  return host;
}
sdmmc_slot_config_t slotConfig() {
  sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
  slot.clk = pins::SD_CLK;
  slot.cmd = pins::SD_CMD;
  slot.d0 = pins::SD_D0;
  slot.d1 = pins::SD_D1;
  slot.d2 = pins::SD_D2;
  slot.d3 = pins::SD_D3;
  slot.d4 = slot.d5 = slot.d6 = slot.d7 = GPIO_NUM_NC;
  slot.cd = SDMMC_SLOT_NO_CD;  // read by the drive itself: the board's level is the other way round
  slot.wp = SDMMC_SLOT_NO_WP;
  slot.width = 4;
  slot.flags = 0;
  return slot;
}

// Signal timing: settings sd.phase and sd.drive (DESIGN §14), cached here for the write wrapper.
// sd.phase: when the host changes its outputs relative to the card clock (SDMMC.clock.phase_dout
// codes: 0 = 0°, 1 = 90°, 4 = 180°, 6 = 270°). IDF sets 90° at every clock change; on the bench
// wiring writes then failed at 20 MHz (CRC errors, the card left waiting for data), while 180°
// passed 64 MB at 10, 20 and 40 MHz (0.164; 0°, 90° and 270° failed at 20). Applied after every
// mount and clock change, and before every write (the mount itself may format).
// sd.drive: the pad drive strength of CLK, CMD and D0-D3 (0-3; the host sets 2). Weaker means
// slower edges: less ringing on a long cable. Applied after every mount (the host resets the pins
// then) and when changed.
std::atomic<uint32_t> phaseCode{4};
std::atomic<int> driveCap{2};
uint32_t phaseCodeOf(long deg) { return deg == 0 ? 0 : deg == 90 ? 1 : deg == 270 ? 6 : 4; }
void applyPhase() {
  const uint32_t p = phaseCode;
  if (SDMMC.clock.phase_dout != p) SDMMC.clock.phase_dout = p;
}
void applyDrive() {
  for (gpio_num_t p : {pins::SD_CLK, pins::SD_CMD, pins::SD_D0, pins::SD_D1, pins::SD_D2, pins::SD_D3})
    gpio_set_drive_capability(p, (gpio_drive_cap_t)driveCap.load());
}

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
string probeWhy() {
  sdmmc_host_t host = hostConfig(SDMMC_FREQ_DEFAULT);
  const sdmmc_slot_config_t slot = slotConfig();
  if (sdmmc_host_init() != ESP_OK) return "";
  string why;
  sdmmc_card_t *c = (sdmmc_card_t *)calloc(1, sizeof(sdmmc_card_t));
  uint8_t *b = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  if (c && b && sdmmc_host_init_slot(host.slot, &slot) == ESP_OK && sdmmc_card_init(&host, c) == ESP_OK &&
      sdmmc_read_sectors(c, b, 0, 1) == ESP_OK) {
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
  host.deinit_p(host.slot);
  return why;
}

// `sd probe`'s write check: saves 8 sectors at lba, writes a pattern over them from an aligned
// internal buffer, reads it back and compares, then writes the saved sectors back.
string writeCheck(sdmmc_card_t *c, uint32_t lba) {
  constexpr uint32_t N = 8, SEC = 512;
  uint8_t *old = (uint8_t *)heap_caps_aligned_alloc(64, N * SEC, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  uint8_t *w = (uint8_t *)heap_caps_aligned_alloc(64, N * SEC, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  uint8_t *r = (uint8_t *)heap_caps_aligned_alloc(64, N * SEC, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  char b[160];
  if (!old || !w || !r) snprintf(b, sizeof b, "out of memory");
  else if (sdmmc_read_sectors(c, old, lba, N) != ESP_OK) snprintf(b, sizeof b, "FAIL: the sectors couldn't be read first");
  else {
    uint32_t x = 0x9E3779B9u ^ lba;
    for (uint32_t i = 0; i < N * SEC; i += 4) {
      x = x * 1664525u + 1013904223u;
      memcpy(w + i, &x, 4);
    }
    memset(r, 0x5A, N * SEC);
    const esp_err_t we = sdmmc_write_sectors(c, w, lba, N);
    const esp_err_t re = we == ESP_OK ? sdmmc_read_sectors(c, r, lba, N) : ESP_OK;
    uint32_t differ = 0, unchanged = 0;
    for (uint32_t i = 0; i < N * SEC; i++) {
      if (r[i] == w[i]) continue;
      differ++;
      unchanged += r[i] == old[i];
    }
    if (we != ESP_OK) snprintf(b, sizeof b, "FAIL: the write returned %s", esp_err_to_name(we));
    else if (re != ESP_OK) snprintf(b, sizeof b, "FAIL: reading it back returned %s", esp_err_to_name(re));
    else if (differ)
      snprintf(b, sizeof b, "FAIL: %lu of %lu bytes differ%s", (unsigned long)differ, (unsigned long)(N * SEC),
               unchanged == differ ? " (unchanged: the card ignored the write)" : "");
    else snprintf(b, sizeof b, "ok (%lu sectors at %lu, put back afterwards)", (unsigned long)N, (unsigned long)lba);
    if (we == ESP_OK) sdmmc_write_sectors(c, old, lba, N);
  }
  heap_caps_free(old);
  heap_caps_free(w);
  heap_caps_free(r);
  return b;
}

// `sd probe` (wiring check, the card not mounted): card detect with a pull-down and with the
// pull-up; CMD and D0-D3 against both pulls; then the card, ignoring card detect, in 4-bit at
// 20 MHz, 4-bit at 400 kHz and 1-bit at 400 kHz: read sector 0, and the write check near the end
// of the card. A failure that only 20 MHz shows is timing (sd.phase, sd.drive, the cable); 1-bit
// working and 4-bit not is D1-D3; all failing is CLK, CMD, D0 or power.
string probeReport() {
  string s;
  char b[200];
  gpio_set_pull_mode(pins::SD_DET, GPIO_PULLDOWN_ONLY);
  delay(5);
  const int down = gpio_get_level(pins::SD_DET);
  gpio_set_pull_mode(pins::SD_DET, GPIO_PULLUP_ONLY);
  delay(5);
  const int up = gpio_get_level(pins::SD_DET);
  snprintf(b, sizeof b, "card detect (GPIO%d): %s with a pull-down, %s with the pull-up: ", (int)pins::SD_DET, down ? "high" : "low",
           up ? "high" : "low");
  s = b;
  s += down && up    ? "held high: the board says a card is in.\n"
       : !down && !up ? "held low: the board's switch says there's no card.\n"
       : !down && up  ? "open: a card is in (the switch is open), or, with no card in, the DET wire isn't connected.\n"
                      : "follows the pull the wrong way round.\n";
  // The 4682's pull-ups are about as weak as the ESP's, so a connected line follows the pulls too:
  // only "held" means something stronger drives it (a short, or a wire on the wrong pin). Left
  // floating afterwards (the slot config wants none).
  static constexpr struct {
    const char *name;
    gpio_num_t pin;
  } LINES[] = {{"CMD", pins::SD_CMD}, {"D0", pins::SD_D0}, {"D1", pins::SD_D1}, {"D2", pins::SD_D2}, {"D3", pins::SD_D3}};
  s += "lines (\"weak\" is normal; \"held\" means something stronger drives it; D3 is usually held high by the card's own "
       "pull-up):";
  for (const auto &l : LINES) {
    gpio_input_enable(l.pin);
    gpio_set_pull_mode(l.pin, GPIO_PULLDOWN_ONLY);
    delay(2);
    const int d = gpio_get_level(l.pin);
    gpio_set_pull_mode(l.pin, GPIO_PULLUP_ONLY);
    delay(2);
    const int u = gpio_get_level(l.pin);
    gpio_set_pull_mode(l.pin, GPIO_FLOATING);
    snprintf(b, sizeof b, " %s(GPIO%d) %s", l.name, (int)l.pin, d && u ? "held high" : !d && u ? "weak" : !d ? "held low" : "?");
    s += b;
  }
  s += "\n";
  struct Try {
    int khz, width;
  };
  static constexpr Try TRIES[] = {{SDMMC_FREQ_DEFAULT, 4}, {SDMMC_FREQ_PROBING, 4}, {SDMMC_FREQ_PROBING, 1}};
  uint8_t *buf = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  for (const Try &t : TRIES) {
    sdmmc_host_t host = hostConfig(t.khz);
    sdmmc_slot_config_t slot = slotConfig();
    slot.width = t.width;
    sdmmc_card_t *c = (sdmmc_card_t *)calloc(1, sizeof(sdmmc_card_t));
    const uint32_t t0 = millis();
    esp_err_t e = sdmmc_host_init();
    if (e == ESP_OK) e = sdmmc_host_init_slot(host.slot, &slot);
    if (e == ESP_OK) e = c && buf ? sdmmc_card_init(&host, c) : ESP_ERR_NO_MEM;
    if (e == ESP_OK) {
      applyDrive();
      applyPhase();
      const esp_err_t r = sdmmc_read_sectors(c, buf, 0, 1);
      snprintf(b, sizeof b, "card, %d-bit up to %d kHz: answers, \"%.*s\", %llu MB, %d-bit %d kHz, in %lu ms; sector 0 %s\n", t.width,
               t.khz, (int)strnlen(c->cid.name, sizeof c->cid.name), c->cid.name,
               (unsigned long long)c->csd.capacity * c->csd.sector_size >> 20, 1 << c->log_bus_width, c->real_freq_khz,
               (unsigned long)(millis() - t0),
               r != ESP_OK ? esp_err_to_name(r) : buf[510] == 0x55 && buf[511] == 0xAA ? "read, boot signature present" : "read, no boot signature");
      s += b;
      s += "  write: " + writeCheck(c, c->csd.capacity - 64 - 8 * (uint32_t)(&t - TRIES)) + "\n";
    } else {
      snprintf(b, sizeof b, "card, %d-bit up to %d kHz: doesn't answer (%s, %lu ms)\n", t.width, t.khz, esp_err_to_name(e),
               (unsigned long)(millis() - t0));
      s += b;
    }
    free(c);
    host.deinit_p(host.slot);
  }
  heap_caps_free(buf);
  configDet();
  return s;
}

// Mounts the card (call only while the card-detect pin says one is in). quiet: no log line when
// the card doesn't answer (the 3 s retries) unless the reason changed. silent: just put in (the
// insertion grace): no log line and no error state at all, the card may still be going in.
bool mountCard(bool formatIfFails, bool quiet, bool silent = false) {
  const sdmmc_host_t host = hostConfig(wantKhz());
  const sdmmc_slot_config_t slot = slotConfig();
  esp_vfs_fat_mount_config_t mc = VFS_FAT_MOUNT_DEFAULT_CONFIG();
  mc.format_if_mount_failed = formatIfFails;
  mc.max_files = 8;
  mc.allocation_unit_size = 32 * 1024;
  sdmmc_card_t *c = nullptr;
  const uint32_t t0 = millis();
  quietDriver(true);
  const esp_err_t e = esp_vfs_fat_sdmmc_mount(MOUNT, &host, &slot, &mc, &c);
  if (e != ESP_OK) {
    // ESP_FAIL: the card answered, but has no usable file system. Anything else: it doesn't
    // answer (not pushed in fully, wiring, power, a broken card).
    unusable = e == ESP_FAIL;
    if (silent) {
      quietDriver(false);
      return false;
    }
    string why = unusable ? probeWhy() : "";
    quietDriver(false);
    if (unusable && why.empty()) why = "The card couldn't be read. Try it in a PC, or format it.";
    if (!unusable) why = "A card is in, but it doesn't answer. Push it in fully, or try another card.";
    bool changed;
    {
      Lock l;
      changed = !st.present || st.error != why;
      st.present = true;
      st.mounted = false;
      st.error = why;
    }
    if (changed || !quiet) CONSOLE.printf("sd: card found, but not usable: %s (%s, %lu ms)\n", why.c_str(), esp_err_to_name(e),
                                          (unsigned long)(millis() - t0));
    webui::setCapability("sd", true);
    return false;
  }
  quietDriver(false);
  unusable = false;
  applyDrive();
  applyPhase();
  const int bits = 1 << c->log_bus_width;
  const bool hs = c->max_freq_khz >= SDMMC_FREQ_HIGHSPEED;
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
    st.bits = bits;
    st.highSpeed = hs;
    st.cardId = idOf(c);
    st.mounts++;
    closing = false;
  }
  makeFolders();
  readSpace();
  usable = true;
  webui::setCapability("sd", true);
  const Info i = info();
  CONSOLE.printf("sd: %s card \"%s\" mounted: %s, %.1f GB, %.1f GB free, SD %d-bit %d kHz%s, in %lu ms\n", i.type.c_str(),
                 i.name.c_str(), i.fs.c_str(), i.totalB / 1e9, i.freeB / 1e9, bits, i.khz, hs ? " (high speed)" : "",
                 (unsigned long)(millis() - t0));
  if (wantKhz() > c->max_freq_khz)
    CONSOLE.printf("sd: the card doesn't support high speed: %d kHz instead of %d\n", c->real_freq_khz, wantKhz());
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
    const ssize_t n = write(fd, buf, BLOCK);
    if (n != (ssize_t)BLOCK) {
      ok = false;
      s.error = "Writing failed at " + std::to_string((uint64_t)k * BLOCK / (1024 * 1024)) + " MB.";
      CONSOLE.printf("sd test: write() returned %d at byte %llu: %s\n", (int)n, (unsigned long long)k * BLOCK, strerror(errno));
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
    case Kind::Tune:  // sd.phase, sd.drive or sd.bufKB changed (the host's registers exist only while mounted)
      if (card) {
        applyPhase();
        applyDrive();
        card->host.unaligned_multi_block_rw_max_chunk_size = bounceSectors;
      }
      r.ok = true;
      break;
    case Kind::Probe:
      r.ok = !card;
      r.msg = card ? "The SD card is in use: `sd eject` it first." : probeReport();
      break;
    case Kind::Mount: {
      if (card) {
        r.ok = true;
        r.msg = "The SD card is already in use.";
        break;
      }
      if (!cardIn()) {
        r.ok = false;
        r.msg = notIn();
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
          if (!st.present || !cardIn()) {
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
    case Kind::Bench: {
      Busy busy;
      if (!busy) {
        CONSOLE.printf("bench,error,%s\n", notIn());
        break;
      }
      const Info i = info();
      CONSOLE.printf("bench-info,card,%s,%s,%.2f GB,%.2f GB free,host sdmmc %d-bit,%d kHz%s\n", i.type.c_str(), i.name.c_str(),
                     i.cardB / 1e9, i.freeB / 1e9, i.bits, i.khz, i.highSpeed ? " (high speed)" : "");
      const string fatDir = string(1, (char)('0' + ff_diskio_get_pdrv_card(card))) + ":" + root();
      r.ok = sdbench::run(card, string(MOUNT) + root(), fatDir, r.arg != 0, i.khz);
      freeDirty = true;
      break;
    }
    case Kind::Clock: {
      if (card) {
        // Up to what the card agreed to at mount (20 MHz, or 40 in high speed) applies at once.
        // More needs the high-speed switch, which happens only at mount: the next one.
        const int khz = std::min(wantKhz(), (int)card->max_freq_khz);
        if (sdmmc_host_set_card_clk(card->host.slot, khz) == ESP_OK) sdmmc_host_get_real_freq(card->host.slot, &card->real_freq_khz);
        // IDF applies a new clock at the start of the next transaction, resetting the output phase
        // to 90°: make that happen now (a status command), then set sd.phase.
        sdmmc_get_status(card);
        applyPhase();
        Lock l;
        st.khz = card->real_freq_khz;
        if (wantKhz() > khz) CONSOLE.printf("sd: %d kHz from the next time the card is mounted\n", wantKhz());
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
  bool detRaw = cardIn(), det = detRaw;
  uint32_t detAt = millis();
  uint32_t insertedAt = 0;  // when the card went in, during the insertion grace; else 0
  for (;;) {
    Req *r = nullptr;
    if (xQueueReceive(reqs, &r, pdMS_TO_TICKS(TICK_MS)) == pdTRUE && r) {
      handle(*r);
      if (r->done) xSemaphoreGive(r->done);
      else delete r;
      continue;
    }
    const uint32_t now = millis();
    // The card-detect pin, debounced.
    const bool raw = cardIn();
    if (raw != detRaw) {
      detRaw = raw;
      detAt = now;
    }
    const bool wasIn = det;
    if (det != detRaw && now - detAt >= DET_SETTLE_MS) det = detRaw;
    if (card) {
      if (!det) {  // taken out
        presence.reset();
        unmountCard(true, false);
        continue;
      }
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
      if (!skipped && presence.poll(ok)) {  // still in, but no longer answers
        presence.reset();
        unmountCard(true, false);
        lastTry = millis();
      }
    } else if (!det) {
      if (wasIn || info().present) {
        bool ejected;
        {
          Lock l;
          ejected = st.ejected;
          st.present = false;
          st.ejected = false;
          st.error.clear();
        }
        unusable = false;
        webui::setCapability("sd", false);
        if (ejected) CONSOLE.println("sd: the card was taken out");
      }
    } else {
      bool ejected;
      {
        Lock l;
        ejected = st.ejected;  // stays unmounted until the card has been taken out
      }
      if (!wasIn) {  // just put in: mount now, and retry quickly for a while
        unusable = false;
        insertedAt = now;
        lastTry = now - RETRY_MS;
      }
      bool settling = false;
      if (insertedAt) {
        settling = now - insertedAt < INSERT_GRACE_MS;
        if (!settling) {  // the grace is over: one normal, logged attempt now
          insertedAt = 0;
          unusable = false;
          lastTry = now - RETRY_MS;
        }
      }
      if (ejected || (unusable && !settling) || now - lastTry < (settling ? INSERT_RETRY_MS : RETRY_MS)) continue;
      lastTry = now;
      // Silent attempts leave the state alone, so the first failure after the grace is logged
      // (quiet only suppresses repeats of the same reason).
      mountCard(false, wasIn, settling);
    }
  }
}

// ------------------------------------------------------------------ console
using console::Args;
using console::Out;

void printInfo(Out &out) {
  const Info i = info();
  if (i.mounted)
    out.printf("sd: %s \"%s\", %s, card %.2f GB, file system %.2f GB, %.2f GB free; SD %d-bit %d kHz%s; folder sd:%s\n",
               i.type.c_str(), i.name.c_str(), i.fs.c_str(), i.cardB / 1e9, i.totalB / 1e9, i.freeB / 1e9, i.bits, i.khz,
               i.highSpeed ? " (high speed)" : "", root().c_str());
  else if (i.ejected)
    out.println("sd: unmounted (Safely remove): take the card out, or `sd mount` to use it again");
  else if (i.present)
    out.printf("sd: a card is in, but it can't be used: %s\n", i.error.c_str());
  else
    out.println("sd: no card");
  out.printf("sd: card detect (GPIO%d) %s%s\n", (int)pins::SD_DET, gpio_get_level(pins::SD_DET) ? "high: a card is in" : "low: no card",
             simOut ? "; simulated removal on" : "");
  if (i.mounted) {
    // What the host really has (the register), against the settings.
    static constexpr int DEG[8] = {0, 90, -1, -1, 180, -1, 270, -1};
    gpio_drive_cap_t cap = GPIO_DRIVE_CAP_DEFAULT;
    gpio_get_drive_capability(pins::SD_CLK, &cap);
    out.printf("sd: timing: output %d° (sd.phase %s), signal strength %d (sd.drive %s)\n", DEG[SDMMC.clock.phase_dout & 7],
               settings::registry().get("sd.phase").c_str(), (int)cap, settings::registry().get("sd.drive").c_str());
  }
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
  if (w == "bench") {
    if (!a[2].empty() && a[2] != "quick") return false;
    if (!mounted()) {
      out.printf("  ! %s\n", notIn());
      return true;
    }
    Req *r = new Req;
    r->kind = Kind::Bench;
    r->arg = a[2] == "quick";
    if (xQueueSend(reqs, &r, 0) != pdTRUE) {
      delete r;
      out.println("  ! the SD task is busy; try again");
      return true;
    }
    out.println("sd bench: started; the results (CSV lines \"bench,...\") follow in the log (about 2 minutes, quick 30 s). "
                "Eject the disk in the drive first: nothing else should use the card meanwhile.");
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
  if (w == "probe") {
    Req r;
    r.kind = Kind::Probe;
    ask(r, 30000);
    out.print(r.msg.c_str());
    if (!r.msg.empty() && r.msg.back() != '\n') out.println("");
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
      out.println("  the card now acts as if taken out (file operations fail, card detect reads \"no card\") until `sd simulate back`");
    } else if (a[2] == "other") {
      simOther = true;
      out.println("  cards mounted from now on get a different id, as if another card went in (`sd simulate off` ends it)");
    } else if (a[2] == "back") {
      simRemove = simOut = false;
      out.printf("  the card goes back in%s\n", simOther ? ", as another card" : "");
    } else if (a[2] == "busy") {
      const long ms = atol(a[3].c_str());
      if (ms < 1 || ms > (long)SIM_BUSY_MAX) return false;
      simBusyMs = (uint32_t)ms;
      out.printf("  the card now looks busy for %ld ms after each write command, until `sd simulate off`\n", ms);
    } else if (a[2] == "off") {
      simBusyMs = 0;
      simRemove = simOut = simOther = false;
      out.println("  simulation off");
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
               {"20", "20 MHz", "The speed every SD card supports. Try it if a card gives errors at 40 MHz."},
               {"40", "40 MHz", "High speed: the fastest this connection allows, if the card supports it (most do). "
                                "Recommended."}};
  d.advanced = true;
  d.order = 10;
  r.add(d);
  r.onChange("sd.mhz", [](const settings::Def &, const std::string &) {
    if (!task) return;
    Req *q = new Req;
    q->kind = Kind::Clock;
    if (xQueueSend(reqs, &q, 0) != pdTRUE) delete q;
  });

  // Signal timing, for other wiring or cards (DESIGN §14). Advanced: the defaults passed every test.
  d = settings::Def();
  d.key = "sd.phase";
  d.group = "storage";
  d.label = "SD card output timing";
  d.tip = "When the drive changes its signals to the SD card, against the card's clock. Change it only if writing to the "
          "card gives errors at one speed but not at others.";
  d.type = settings::Type::Enum;
  d.def = "180";
  d.options = {{"0", "0°", "Changes with the clock edge. Failed on the test wiring."},
               {"90", "90°", "A quarter of a clock later: what the SD driver uses. Writes failed at 20 MHz on the test wiring."},
               {"180", "180°", "Half a clock later, in the middle between the card's readings. Worked at every speed. Recommended."},
               {"270", "270°", "Three quarters of a clock later. Failed at 20 MHz on the test wiring."}};
  d.advanced = true;
  d.order = 12;
  r.add(d);
  r.onChange(
      "sd.phase",
      [](const settings::Def &, const std::string &v) {
        phaseCode = phaseCodeOf(strtol(v.c_str(), nullptr, 10));
        if (!task) return;
        Req *q = new Req;
        q->kind = Kind::Tune;
        if (xQueueSend(reqs, &q, 0) != pdTRUE) delete q;
      },
      true);

  d = settings::Def();
  d.key = "sd.drive";
  d.group = "storage";
  d.label = "SD card signal strength";
  d.tip = "How hard the drive drives its signals to the SD card. A weaker setting gives gentler edges, which can help with a "
          "long or untidy cable.";
  d.type = settings::Type::Enum;
  d.def = "2";
  d.options = {{"0", "Weakest", "The gentlest edges: try it if a long cable gives errors."},
               {"1", "Weak", "Gentler edges than normal."},
               {"2", "Normal", "What the SD driver uses. Recommended."},
               {"3", "Strongest", "The sharpest edges, for a heavily loaded line."}};
  d.advanced = true;
  d.order = 13;
  r.add(d);
  r.onChange(
      "sd.drive",
      [](const settings::Def &, const std::string &v) {
        driveCap = (int)strtol(v.c_str(), nullptr, 10);
        if (!task) return;
        Req *q = new Req;
        q->kind = Kind::Tune;
        if (xQueueSend(reqs, &q, 0) != pdTRUE) delete q;
      },
      true);

  d = settings::Def();
  d.key = "sd.bufKB";
  d.group = "storage";
  d.label = "SD card copy buffer";
  d.tip = "Disk images are copied to and from the SD card through a buffer in the drive's fast memory, made for each "
          "transfer. A bigger one is faster but briefly uses more of that memory.";
  d.type = settings::Type::Enum;
  d.def = "32";
  d.options = {{"8", "8 KB", "The SD driver's own size: the slowest, using the least memory."},
               {"16", "16 KB", "A little faster."},
               {"32", "32 KB", "Faster, still small. Recommended."},
               {"64", "64 KB", "The fastest, but uses the most memory while copying."}};
  d.advanced = true;
  d.order = 14;
  r.add(d);
  r.onChange(
      "sd.bufKB",
      [](const settings::Def &, const std::string &v) {
        bounceSectors = (uint32_t)strtol(v.c_str(), nullptr, 10) * 2;
        if (!task) return;
        Req *q = new Req;
        q->kind = Kind::Tune;
        if (xQueueSend(reqs, &q, 0) != pdTRUE) delete q;
      },
      true);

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
  o["bits"] = i.bits;
  o["error"] = i.error;
}

}  // namespace

// ------------------------------------------------------------------ a slow card (simulated)
// `sd simulate busy <ms>`: after each write command, the card's status says "not ready" for <ms>,
// so the SD driver's own wait (sdmmc_wait_for_idle: CMD13 polls, sleeping a tick now and then)
// runs as it would for a slow card. The linker sends these calls here (--wrap,
// main/CMakeLists.txt); with the simulation off they pass straight through.
extern "C" esp_err_t __real_sdmmc_write_sectors(sdmmc_card_t *card, const void *src, size_t start, size_t count);
extern "C" esp_err_t __real_sdmmc_wait_for_idle(sdmmc_card_t *card, uint32_t status);
extern "C" esp_err_t __real_sdmmc_send_cmd_send_status(sdmmc_card_t *card, uint32_t *status);
namespace {
std::atomic<TaskHandle_t> simWriter{nullptr};  // the task inside sdmmc_write_sectors
std::atomic<int64_t> simUntil{0};
}  // namespace
// Every write (FATFS, the bench, the probe) also comes here first: sd.phase is applied before it,
// since IDF resets the phase whenever it changes the clock (a mount, which may format).
extern "C" esp_err_t __wrap_sdmmc_write_sectors(sdmmc_card_t *card, const void *src, size_t start, size_t count) {
  sdcard::applyPhase();
  if (!simBusyMs) return __real_sdmmc_write_sectors(card, src, start, count);
  simWriter = xTaskGetCurrentTaskHandle();
  const esp_err_t e = __real_sdmmc_write_sectors(card, src, start, count);
  simWriter = nullptr;
  return e;
}
extern "C" esp_err_t __wrap_sdmmc_wait_for_idle(sdmmc_card_t *card, uint32_t status) {
  const uint32_t ms = simBusyMs;
  if (ms && simWriter == xTaskGetCurrentTaskHandle()) {  // after a write, not a read
    simUntil = esp_timer_get_time() + (int64_t)ms * 1000;
    status &= ~MMC_R1_READY_FOR_DATA;
  }
  return __real_sdmmc_wait_for_idle(card, status);
}
extern "C" esp_err_t __wrap_sdmmc_send_cmd_send_status(sdmmc_card_t *card, uint32_t *status) {
  const esp_err_t e = __real_sdmmc_send_cmd_send_status(card, status);
  if (e == ESP_OK && status && esp_timer_get_time() < simUntil) *status &= ~MMC_R1_READY_FOR_DATA;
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
  quietDriver(false);
  configDet();
  delay(2);
  if (cardIn()) mountCard(false, false);
  else CONSOLE.println("sd: no card");
  console::add({"sd", "[test [MB]|speed|bench [quick]|eject|mount|probe|format FORMAT|simulate remove|back|other|busy <ms>|off]",
                "SD card: state and card detect; read/write test (default 256 MB, runs in the background); 4 MB speed; benchmark (CSV); "
                "safely remove; mount again; wiring check (card detect, and the card ignoring it); format (erases it); "
                "simulate a removal, another card or a slow one (busy <ms> after each write)",
                "The SD card: what's on it and how fast it is.", "storage", console::SLOW, cmdSd});
  state::provide("sd", sdState, 500);
}

void start() {
  if (task) return;
  // The stack can be in PSRAM: this task never writes to flash.
  xTaskCreatePinnedToCoreWithCaps(sdTask, "sd", 8192, nullptr, 1, &task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

}  // namespace sdcard
