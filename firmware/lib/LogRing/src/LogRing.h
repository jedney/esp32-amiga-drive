// LogRing.h - a fixed-size byte ring of complete log lines, each with a sequence number, a
// timestamp, a source and a level. The console, the event log and ESP-IDF's log all feed one
// ring; the console `log` command and the web UI read it back from any sequence number.
// Plain C++17, no ESP-IDF dependencies. Not thread-safe: the caller locks.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <vector>

namespace logring {

enum class Src : uint8_t { Console, Evt, Sys, Web };
const char *srcName(Src s);  // "console", "evt", "sys", "web"

struct Line {
  uint32_t seq = 0;  // 1, 2, 3, ... with no gaps for as long as the ring exists
  uint32_t ms = 0;   // milliseconds since boot
  Src src = Src::Console;
  char level = 'I';  // E, W, I, D, V (ESP-IDF's letters); console lines are 'I'
  const char *text = nullptr;  // NUL-terminated, without the newline; valid during the callback
  size_t len = 0;
};

struct ReadResult {
  size_t lines = 0;     // lines delivered
  uint32_t lastSeq = 0; // seq of the last line delivered (sinceSeq if none)
  bool gap = false;     // lines after sinceSeq were already dropped: some are missing
};

class Ring {
public:
  static constexpr size_t HEADER = 12;  // seq, ms, src, level, length

  // mem: `bytes` of storage the ring uses (for example PSRAM); it is not freed.
  // maxLine: longer lines are truncated to this many bytes (and to what fits in the ring).
  Ring(void *mem, size_t bytes, size_t maxLine = 512);

  // Appends one line (any trailing '\r'/'\n' removed). Drops the oldest lines to make room.
  // Returns its sequence number.
  uint32_t append(uint32_t ms, Src src, char level, const char *text, size_t len);

  // Delivers the lines with seq > sinceSeq, oldest first, until their text totals at least
  // maxBytes (always at least one line if there is one).
  ReadResult read(uint32_t sinceSeq, size_t maxBytes, const std::function<void(const Line &)> &cb) const;

  uint32_t firstSeq() const { return count_ ? first_ : 0; }  // oldest line held; 0 when empty
  uint32_t lastSeq() const { return next_ - 1; }             // newest line ever written; 0 at first
  size_t lines() const { return count_; }
  size_t used() const { return used_; }
  size_t capacity() const { return cap_; }
  uint32_t dropped() const { return first_ - 1; }  // lines pushed out so far

private:
  void put(size_t at, const void *src, size_t n);
  void get(size_t at, void *dst, size_t n) const;
  void dropOldest();

  uint8_t *buf_;
  size_t cap_, maxLine_;
  size_t head_ = 0, used_ = 0, count_ = 0;  // head_: offset of the oldest line
  uint32_t first_ = 1, next_ = 1;
  mutable std::vector<char> scratch_;
};

}  // namespace logring
