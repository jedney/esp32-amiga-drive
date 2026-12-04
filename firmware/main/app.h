// app.h - small platform helpers shared by the firmware modules in main/ (plain ESP-IDF).
#pragma once
#include <stdarg.h>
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

// The main loop's task priority (task `main`, main.cpp: LEDs, button, touch logo).
constexpr UBaseType_t MAIN_LOOP_PRIORITY = 1;
// A stretch of CPU-bound work at the main loop's priority: FreeRTOS then shares core 1 between the
// two each tick, so the main loop waits at most a tick for its pass. Sleeping between pieces at a
// worker's own priority wasn't enough (0.127): each sleep lasts only to the next tick, and the main
// loop's passes were spread over 40-90 ms. Hold no lock the USB task needs while lowered.
struct AtMainLoopPriority {
  const UBaseType_t was = uxTaskPriorityGet(nullptr);
  AtMainLoopPriority() {
    if (was > MAIN_LOOP_PRIORITY) vTaskPrioritySet(nullptr, MAIN_LOOP_PRIORITY);
  }
  ~AtMainLoopPriority() {
    if (was > MAIN_LOOP_PRIORITY) vTaskPrioritySet(nullptr, was);
  }
  AtMainLoopPriority(const AtMainLoopPriority &) = delete;
  AtMainLoopPriority &operator=(const AtMainLoopPriority &) = delete;
};

namespace console {
// Where a console command writes its output: the UART console (CONSOLE), a web response buffer
// (the web API), ... Implementations provide write(); printf/print/println format into it.
struct Out {
  virtual void write(const char *s, size_t n) = 0;
  int printf(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
  int vprintf(const char *fmt, va_list ap);
  void print(const char *s);
  void println(const char *s = "");
  void println(const std::string &s) { println(s.c_str()); }
  virtual ~Out() = default;
};
// Collects output in a string (e.g. for a web response).
struct StringOut : Out {
  std::string text;
  void write(const char *s, size_t n) override { text.append(s, n); }
};
// The same, up to `cap` bytes (the web console); the rest is dropped and `truncated` set.
struct CappedOut : Out {
  std::string text;
  size_t cap;
  bool truncated = false;
  explicit CappedOut(size_t capBytes) : cap(capBytes) {}
  void write(const char *s, size_t n) override {
    if (text.size() + n > cap) {
      n = text.size() < cap ? cap - text.size() : 0;
      truncated = true;
    }
    text.append(s, n);
  }
};
}  // namespace console

// The console on the UART/COM port (UART0, 115200 baud). The native USB port belongs to the
// Greaseweazle device. Safe to call from any task. Everything written to it also goes to the
// log ring (main/logtee.*), and, while a console command runs for another Out (the web), to that
// Out too when written from the command's task (so a module's own messages reach the caller).
class Console : public console::Out {
public:
  void begin();  // installs the UART driver (stdout and ESP_LOG go through it too)
  void write(const char *s, size_t n) override;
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
