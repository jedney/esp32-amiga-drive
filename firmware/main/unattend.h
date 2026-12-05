// unattend.h - unattended setup from the SD card (docs/DESIGN.md §20).
//
// A drive that hasn't been set up (every setting at its default: new, or after a settings factory
// reset) that finds unattend.ini in the root of its SD card at start-up checks every line of it.
// All fine: the settings are applied, the card is formatted (the file and its passwords go, the
// drive's folders are made) and the drive restarts. Anything wrong: nothing changes, the card
// stays as it is, and the mistakes go to unattend.log beside the file. A drive that is already set
// up leaves the file alone and warns (it may hold passwords). The outcome is kept in
// /unattend-report.json in the drive's memory until the web page (or `unattend`) has shown it.
//
// The file comes from GET /api/settings/unattend.ini (the Maintenance page): this drive's
// settings, passwords as {PASSWORD}, defaults commented out (settings::Registry::toIni).
#pragma once
#include <string>

namespace unattend {

// The routes (GET /api/settings/unattend.ini, GET /api/unattend) and the `unattend` command.
// Before web::begin().
void begin();
// At start-up, after sdcard::start() (formatting needs the SD task) and after every module has
// registered its settings. Restarts the drive when it applied a file.
void atBoot();
// The INI: this drive's settings, or (example) every setting at its default.
std::string make(bool example);

}  // namespace unattend
