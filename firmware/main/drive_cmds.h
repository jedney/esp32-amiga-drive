// drive_cmds.h - the drive's console commands: status, disk sets and the changer (insert, next,
// remove, disks, reload), the inserted disk (adf), storage (ls, newdisk, seed, sync, bench) and
// the `opt` shortcuts for the drive settings.
#pragma once

#include "app.h"

namespace drivecmds {

void begin();  // registers the commands; call after media::begin() and before gwdev::begin()

void printStatus(console::Out &out);

}  // namespace drivecmds
