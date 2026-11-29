// pins.h - the drive's GPIO allocation (ESP32-S3 N16R8). Every module takes its pins from here.
//
// Free: GPIO 2, 8, 9, 14, 17, 18, 38, 47.
// Not available: GPIO 19/20 (native USB D-/D+), 26-32 (flash), 33-37 (octal PSRAM),
// 43/44 (console UART0 TX/RX, via the CH343). Strapping pins: 0 (the BOOT button), 3, 45, 46.
#pragma once

#include "driver/gpio.h"

namespace pins {

// User interface
constexpr gpio_num_t BUTTON = GPIO_NUM_0;       // BOOT button, input with pull-up, active low
constexpr gpio_num_t STATUS_LED = GPIO_NUM_48;  // WS2812, 1 pixel

// Front panel
constexpr gpio_num_t TOUCH_LOGO = GPIO_NUM_1;     // copper foil behind the case's logo: touch channel 1
constexpr gpio_num_t ACTIVITY_LED = GPIO_NUM_21;  // red drive light, anode here, cathode to GND, no resistor

// I2S amplifier (MAX98357A): drive sounds
constexpr gpio_num_t I2S_LRC = GPIO_NUM_42;
constexpr gpio_num_t I2S_BCLK = GPIO_NUM_41;
constexpr gpio_num_t I2S_DOUT = GPIO_NUM_40;
constexpr gpio_num_t AMP_SD = GPIO_NUM_39;  // high = on, low = shutdown

// RFID reader (RC522, 3.3 V): SPI3 through the GPIO matrix, 4 MHz (<= 10 MHz). Driver: rfid.*.
constexpr gpio_num_t RFID_SS = GPIO_NUM_4;
constexpr gpio_num_t RFID_SCK = GPIO_NUM_5;
constexpr gpio_num_t RFID_MOSI = GPIO_NUM_6;
constexpr gpio_num_t RFID_MISO = GPIO_NUM_7;
constexpr gpio_num_t RFID_IRQ = GPIO_NUM_15;  // optional, active low
constexpr gpio_num_t RFID_RST = GPIO_NUM_16;  // low = hard power-down

// SD card (microSD module, 3.3 V, no card-detect pin): SPI2_HOST (FSPI), its own bus, every
// signal on its IO_MUX pin (no GPIO matrix, so the clock may go to 40 MHz). spi_bus_config_t:
// quadwp_io_num = -1, quadhd_io_num = -1. Driver: sdcard.*.
constexpr gpio_num_t SD_CS = GPIO_NUM_10;
constexpr gpio_num_t SD_MOSI = GPIO_NUM_11;
constexpr gpio_num_t SD_SCK = GPIO_NUM_12;
constexpr gpio_num_t SD_MISO = GPIO_NUM_13;

// Puts the peripherals that have no driver yet into a defined, quiet state: amplifier shut down,
// RC522 powered down, both SPI chip selects high (deselected), the drive light off. Called first
// thing at boot, and by the bring-up tests when they finish; a driver takes its pins over when it
// starts. TOUCH_LOGO is left alone: the touch driver sets it up, with no pull-up or pull-down.
void idle();
// The SD card driver owns SD_CS from now on: idle() leaves it alone.
void claimSd();
// The RFID driver (rfid.*) owns RFID_RST and RFID_SS from now on: idle() leaves them alone.
void claimRfid();
// The drive light (activity_led.*) owns ACTIVITY_LED from now on: idle() leaves it alone.
void claimActivityLed();

}  // namespace pins
