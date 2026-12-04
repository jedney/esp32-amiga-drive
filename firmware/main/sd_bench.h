// sd_bench.h - `sd bench`: an SD card benchmark that doesn't depend on the bus (SPI or SD mode),
// so both hosts can be compared with the same command (docs/TEST_PLAN.md, SD-B).
#pragma once

#include <string>

#include "sd_protocol_types.h"  // sdmmc_card_t

namespace sdbench {

// Runs the suite on the mounted card, printing one CSV line per result to CONSOLE ("bench,...").
// The SD task only, holding an sdcard::Busy. `dir` is the VFS folder for the test files
// ("/sd/amiga"), `fatDir` the same folder for FatFs's own calls ("0:/amiga"). quick: smaller sizes.
// Raw sector tests write only inside a test file the suite created, so the file system is safe;
// nothing else should use the card meanwhile (eject the disk in the drive first).
bool run(sdmmc_card_t *card, const std::string &dir, const std::string &fatDir, bool quick, int khz);

}  // namespace sdbench
