// app.h - small platform helpers shared by the firmware modules in main/ (plain ESP-IDF).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>

#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

// Milliseconds since boot (wraps after 49 days; compare with unsigned subtraction).
inline uint32_t millis() { return (uint32_t)(esp_timer_get_time() / 1000); }
// Blocks the calling task (at least one tick).
inline void delay(uint32_t ms) {
  const TickType_t t = pdMS_TO_TICKS(ms);
  vTaskDelay(t ? t : 1);
}
// Busy-waits.
inline void delayMicroseconds(uint32_t us) { esp_rom_delay_us(us); }

// The console on the UART/COM port (UART0, 115200 baud). The native USB port belongs to the
// Greaseweazle device. Safe to call from any task.
class Console {
public:
  void begin();  // installs the UART driver (stdout and ESP_LOG go through it too)
  int printf(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
  void print(const char *s);
  void println(const char *s = "");
  void println(const std::string &s) { println(s.c_str()); }
  int read();  // next received character, or -1
};
extern Console CONSOLE;

// String helpers.
inline bool startsWith(const std::string &s, const char *prefix) {
  return s.compare(0, std::char_traits<char>::length(prefix), prefix) == 0;
}
inline std::string trimmed(const std::string &s) {
  const size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}
