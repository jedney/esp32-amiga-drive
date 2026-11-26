// logtee.h - the log ring: everything printed to the console (CONSOLE), every [evt] line and
// every ESP-IDF log line, kept in a 64 KB ring in PSRAM for the console `log` command and the
// web UI. The UART still shows everything as before.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "LogRing.h"

namespace logtee {

// Allocates the ring and hooks ESP-IDF's log output. Call right after CONSOLE.begin().
void begin();

// Console output (from Console::write): split into lines, per task, and appended.
void consoleText(const char *s, size_t n);

// While one exists, console output from the task that made it is not copied to the ring (the
// `log` command's own output, which would otherwise fill the ring with copies of old lines).
struct Quiet {
  Quiet();
  ~Quiet();
};

// Appends one complete line.
void append(logring::Src src, char level, const char *text, size_t len);

// Called for each new line, with the ring locked: copy what you need and return at once (never
// print, block or log from here).
void onLine(std::function<void(const logring::Line &)> fn);

// Lines with seq > sinceSeq, as for logring::Ring::read. The callback runs with the ring locked:
// it must not print.
logring::ReadResult read(uint32_t sinceSeq, size_t maxBytes, const std::function<void(const logring::Line &)> &cb);
uint32_t lastSeq();

// The last n lines, formatted for the console.
std::vector<std::string> tail(size_t n, bool *gap = nullptr);

}  // namespace logtee
