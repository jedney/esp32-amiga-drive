// uart_console.cpp - the Console declared in app.h, on UART0 through the ESP-IDF UART driver,
// and the formatting helpers of console::Out.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "console.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "logtee.h"

Console CONSOLE;

namespace {
constexpr uart_port_t PORT = UART_NUM_0;
bool ready = false;

// While console::run() runs a command for an Out other than CONSOLE: that task and that Out.
TaskHandle_t volatile captureTask = nullptr;
console::Out *volatile captureOut = nullptr;
}  // namespace

namespace console {

int Out::vprintf(const char *fmt, va_list ap) {
  char buf[256];
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  if (n >= 0 && (size_t)n < sizeof buf) {
    write(buf, (size_t)n);
  } else if (n >= 0) {
    char *big = (char *)malloc((size_t)n + 1);  // a long line: format it again into the heap
    if (big) {
      vsnprintf(big, (size_t)n + 1, fmt, ap2);
      write(big, (size_t)n);
      free(big);
    } else {
      write(buf, sizeof buf - 1);
    }
  }
  va_end(ap2);
  return n;
}

int Out::printf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  const int n = vprintf(fmt, ap);
  va_end(ap);
  return n;
}

void Out::print(const char *s) { write(s, strlen(s)); }

void Out::println(const char *s) {
  write(s, strlen(s));
  write("\n", 1);
}

void setCapture(Out *out) {
  captureOut = nullptr;
  captureTask = out && out != &CONSOLE ? xTaskGetCurrentTaskHandle() : nullptr;
  captureOut = captureTask ? out : nullptr;
}

}  // namespace console

void Console::begin() {
  if (ready) return;
  if (uart_driver_install(PORT, 1024, 4096, 0, nullptr, 0) != ESP_OK) return;
  uart_vfs_dev_use_driver(PORT);  // ESP_LOG and printf go through the same driver
  ready = true;
}

void Console::write(const char *s, size_t n) {
  if (!n) return;
  if (ready) uart_write_bytes(PORT, s, n);  // queued; blocks only if the 4 KB TX buffer is full
  else fwrite(s, 1, n, stdout);             // before begin(): the ROM/VFS console
  logtee::consoleText(s, n);
  console::Out *cap = captureOut;
  if (cap && captureTask == xTaskGetCurrentTaskHandle()) cap->write(s, n);
}

int Console::read() {
  if (!ready) return -1;
  uint8_t c;
  return uart_read_bytes(PORT, &c, 1, 0) == 1 ? c : -1;
}
