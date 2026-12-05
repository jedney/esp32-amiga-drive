// pins.h - the drive's GPIO allocation (ESP32-S3 N16R8). Every module takes its pins from here.
//
// Free: GPIO 9, 14, 17, 18, 47 (and the strapping pins 3, 45, 46).
// Not available: GPIO 19/20 (native USB D-/D+), 26-32 (flash), 33-37 (octal PSRAM),
// 43/44 (console UART0 TX/RX, via the CH343). Strapping pins: 0 (the BOOT button), 3, 45, 46.
// GPIO 39-42 are the pad JTAG pins (MTCK, MTDO, MTDI, MTMS): plain GPIOs here, JTAG goes over USB.
#pragma once

#include "driver/gpio.h"

namespace pins {

// User interface
constexpr gpio_num_t BUTTON = GPIO_NUM_0;       // BOOT button, input with pull-up, active low
constexpr gpio_num_t STATUS_LED = GPIO_NUM_48;  // WS2812, 1 pixel

// Front panel
constexpr gpio_num_t TOUCH_LOGO = GPIO_NUM_8;     // copper foil behind the case's logo: touch channel 8
constexpr gpio_num_t ACTIVITY_LED = GPIO_NUM_21;  // red drive light, anode here, cathode to GND, no resistor

// I2S amplifier (MAX98357A): drive sounds
constexpr gpio_num_t I2S_LRC = GPIO_NUM_10;
constexpr gpio_num_t I2S_BCLK = GPIO_NUM_11;
constexpr gpio_num_t I2S_DOUT = GPIO_NUM_12;
constexpr gpio_num_t AMP_SD = GPIO_NUM_13;  // high = on, low = shutdown

// RFID reader (RC522, 3.3 V): SPI3 through the GPIO matrix, 4 MHz (<= 10 MHz). Driver: rfid.*.
constexpr gpio_num_t RFID_SS = GPIO_NUM_4;
constexpr gpio_num_t RFID_SCK = GPIO_NUM_5;
constexpr gpio_num_t RFID_MOSI = GPIO_NUM_6;
constexpr gpio_num_t RFID_MISO = GPIO_NUM_7;
constexpr gpio_num_t RFID_IRQ = GPIO_NUM_15;  // optional, active low
constexpr gpio_num_t RFID_RST = GPIO_NUM_16;  // low = hard power-down

// SD card (Adafruit 4682 microSD breakout, 3.3 V): the SDMMC host, 4-bit SD mode, 40 MHz high speed.
// The S3 routes SDMMC through the GPIO matrix, so any pins work. The board has its own pull-ups on
// CMD and DAT0-3 (the ESP's internal ones are too weak and stay off). Driver: sdcard.*.
constexpr gpio_num_t SD_CLK = GPIO_NUM_1;
constexpr gpio_num_t SD_D0 = GPIO_NUM_2;
constexpr gpio_num_t SD_CMD = GPIO_NUM_42;
constexpr gpio_num_t SD_D3 = GPIO_NUM_41;
constexpr gpio_num_t SD_D1 = GPIO_NUM_40;
constexpr gpio_num_t SD_D2 = GPIO_NUM_39;
// Card detect: a plain input read by the driver (not the SDMMC host's CD option, whose polarity is
// the other way round). The board holds it low with no card and pulls it high when one is in.
constexpr gpio_num_t SD_DET = GPIO_NUM_38;

// Puts the peripherals that have no driver yet into a defined, quiet state: amplifier shut down,
// RC522 powered down and deselected, the drive light off. Called first thing at boot; a driver
// takes its pins over when it starts. TOUCH_LOGO is left alone: the touch driver sets it up, with no pull-up or pull-down. The
// SD card's pins are left alone too: the board's pull-ups hold them idle until sdcard.* starts.
void idle();
// The RFID driver (rfid.*) owns RFID_RST and RFID_SS from now on: idle() leaves them alone.
void claimRfid();
// The drive light (activity_led.*) owns ACTIVITY_LED from now on: idle() leaves it alone.
void claimActivityLed();
// The sound output (audio_out.*) owns AMP_SD from now on: idle() leaves it alone.
void claimAmp();

}  // namespace pins
