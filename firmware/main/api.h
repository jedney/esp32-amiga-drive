// api.h - the JSON API's handler groups (docs/web-api.md). Each registers its routes
// (web::on), state providers (state::provide) and UI capabilities in its begin(). Call them
// before web::begin().
#pragma once

namespace api {

void beginSystem();    // api_system.cpp: info, ui, state, time, restart; providers sys, rev; ui.wizardDone
void beginDrive();     // api_drive.cpp: insert, next, eject, sync, dir, stats, sets; providers drive, tracks; toasts
void beginSettings();  // api_settings.cpp: settings schema and values, PATCH
void beginConsole();   // api_console.cpp: console commands, run a line, the log
void beginNet();       // api_net.cpp: net status, Wi-Fi scan, join, forget; provider net
void beginLibrary();   // api_library.cpp: disks, collections, Trashcan, import/export, stats; provider library
void beginStorage();   // api_storage.cpp: volumes, files, SD card, moves, jobs, orphans; provider storage
void beginCatalogue(); // api_catalogue.cpp: the software catalogue: status, search, CRC lookup, one title

inline void begin() {
  beginSystem();
  beginDrive();
  beginLibrary();
  beginStorage();
  beginCatalogue();
  beginSettings();
  beginConsole();
  beginNet();
}

}  // namespace api
