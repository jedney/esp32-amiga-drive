// settings_nvs.h - the drive's settings registry (lib/Settings), persisted in NVS namespace
// "ard". Modules register their settings in their own begin(), after settings::begin().
#pragma once

#include "Settings.h"

namespace settings {

// Initialises NVS (erasing it if its format is unusable) and connects the registry to it.
bool begin();

// The one registry. Usable before begin() (nothing is loaded or saved until then).
Registry &registry();

}  // namespace settings
