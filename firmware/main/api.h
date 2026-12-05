// api.h - the JSON API's handler groups (docs/web-api.md). Each registers its routes
// (web::on), state providers (state::provide) and UI capabilities in its begin(). Call them
// before web::begin().
#pragma once
#include <ArduinoJson.h>

#include <string>

namespace api {

void beginSystem();    // api_system.cpp: info, ui, state, time, restart; providers sys, rev; ui.wizardDone
void beginDrive();     // api_drive.cpp: insert, next, eject, sync, dir, stats, sets; providers drive, tracks; toasts
void beginSettings();  // api_settings.cpp: settings schema and values, PATCH
void beginConsole();   // api_console.cpp: console commands, run a line, the log
void beginNet();       // api_net.cpp: net status, Wi-Fi scan, join, forget; provider net
void beginLibrary();   // api_library.cpp: disks, collections, Trashcan, import/export, stats; provider library
void beginStorage();   // api_storage.cpp: volumes, files, SD card, moves, jobs, orphans; provider storage
void beginCatalogue(); // api_catalogue.cpp: the software catalogue: status, search, CRC lookup, one title
void beginUpload();    // api_upload.cpp: uploads, blank disks, downloads, rescan and import of files on storage
void beginRfid();      // api_rfid.cpp: the reader's state, tags, simulation; provider rfid; the RFID Tags page
void beginLabels();    // api_labels.cpp: label pictures, thumbnails, candidates, the prompt, OpenAI jobs; the Labels page
void beginFront();     // api_touch.cpp: the touch logo and the drive light; providers touch and leds
void beginMaint();     // api_maint.cpp: backups, restores, factory reset, firmware updates; the Maintenance page
void beginSound();     // api_sound.cpp: the drive sounds' state and test sounds; provider sound

// A disk as GET /api/disks/{id} gives it (catalogue link resolved). False if there's no such disk.
// Takes the library lock, then maps the catalogue: call it with neither held.
bool diskRecord(const std::string &id, JsonDocument &out);

inline void begin() {
  beginSystem();
  beginDrive();
  beginLibrary();
  beginStorage();
  beginCatalogue();
  beginUpload();
  beginRfid();
  beginLabels();
  beginFront();
  beginMaint();
  beginSound();
  beginSettings();
  beginConsole();
  beginNet();
}

}  // namespace api
