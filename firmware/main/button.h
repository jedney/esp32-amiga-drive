// button.h - the BOOT button (GPIO0, active low) as the "next disk" control.
// GPIO0 is a strapping pin: holding it during reset enters the ROM bootloader, as expected.
#pragma once
#include "DiskSet.h"

namespace button {

void begin();
// Call often. Short = released before 1.5 s (next disk); Long = held 1.5 s (remove);
// VeryLong = still held at 10 s (setup network on).
diskset::Button::Event poll();

}  // namespace button
