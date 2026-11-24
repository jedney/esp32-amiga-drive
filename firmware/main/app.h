// app.h - settings shared by the firmware modules in main/.
#pragma once
#include "sdkconfig.h"

// Console on the UART/COM port (UART0). The native USB port belongs to the Greaseweazle CDC.
#ifndef CONSOLE
#define CONSOLE Serial0
#endif
