// ota.h - firmware updates from the browser, into the other app slot (app0/app1), with automatic
// rollback (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE). docs/DESIGN.md, "Firmware updates".
//
// An update is written while it arrives (esp_ota_write, sequential erases), checked (the image's
// SHA-256, and that it's firmware for this project), and booted. The new firmware then runs a
// self-check (storage mounted, library loaded, USB started, the web server answering itself on
// 127.0.0.1) and, once it has run 30 s without a crash, marks itself valid. A failed check, a
// crash or a watchdog reset before that makes the bootloader go back to the previous version;
// the About and Maintenance pages then say so. OTA never touches the partition table or the
// catalogue (they're flashed over USB).
#pragma once
#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>

namespace ota {

constexpr uint32_t CONFIRM_AFTER_MS = 30000;  // the self-check runs this long after start-up

// The `ota` console command. Call after settings::begin().
void begin();
// Starts the self-check if this firmware is new and waiting for it. Call last in setup().
void startSelfCheck();

// {running, version, state, other:{slot, version, valid}, rolledBack:{slot, version} | null, ...}
void status(JsonObject out);
// Hides the "went back to version X" notice (until another update goes wrong).
void dismissRollback();

// What a .bin says about itself (its esp_app_desc_t, at byte 32), from the first bytes of the
// file (at least HEADER_BYTES). "" if it's firmware for this drive, else why not.
constexpr size_t HEADER_BYTES = 32 + 256;
struct Desc {
  std::string version, project, date, time, idf;
};
std::string checkHeader(const uint8_t *p, size_t n, Desc *out);
// <0, 0, >0: version a older than, the same as, newer than b ("0.12" < "0.13" < "1.0").
int compareVersions(const std::string &a, const std::string &b);

// Writes an update: `first` (the bytes already read, at least HEADER_BYTES) and then the rest
// from `read` (bytes read, 0 at the end, -1 when the sender stopped), `total` bytes in all.
// On success the next start boots it: *from/*to are the versions. "" or why not (plain language);
// *status is an HTTP status for the web API.
using Reader = std::function<int(uint8_t *buf, size_t len)>;
std::string update(const uint8_t *first, size_t head, size_t total, const Reader &read, std::string *from,
                   std::string *to, int *status, const std::function<void(size_t done, size_t total)> &progress = {});

// The other slot, if it holds a firmware that can run: boots it at the next start. "" or why not.
std::string bootOther();

}  // namespace ota
