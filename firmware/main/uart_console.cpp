// uart_console.cpp - the Console declared in app.h, on UART0 through the ESP-IDF UART driver.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"

Console CONSOLE;

namespace {
constexpr uart_port_t PORT = UART_NUM_0;
bool ready = false;

void out(const char *s, size_t n) {
  if (!n) return;
  if (ready) uart_write_bytes(PORT, s, n);  // queued; blocks only if the 4 KB TX buffer is full
  else fwrite(s, 1, n, stdout);             // before begin(): the ROM/VFS console
}
}  // namespace

void Console::begin() {
  if (ready) return;
  if (uart_driver_install(PORT, 1024, 4096, 0, nullptr, 0) != ESP_OK) return;
  uart_vfs_dev_use_driver(PORT);  // ESP_LOG and printf go through the same driver
  ready = true;
}

int Console::printf(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n < 0) return n;
  if ((size_t)n < sizeof buf) {
    out(buf, (size_t)n);
    return n;
  }
  char *big = (char *)malloc((size_t)n + 1);  // a long line: format it again into the heap
  if (!big) {
    out(buf, sizeof buf - 1);
    return n;
  }
  va_start(ap, fmt);
  vsnprintf(big, (size_t)n + 1, fmt, ap);
  va_end(ap);
  out(big, (size_t)n);
  free(big);
  return n;
}

void Console::print(const char *s) { out(s, strlen(s)); }

void Console::println(const char *s) {
  out(s, strlen(s));
  out("\n", 1);
}

int Console::read() {
  if (!ready) return -1;
  uint8_t c;
  return uart_read_bytes(PORT, &c, 1, 0) == 1 ? c : -1;
}
