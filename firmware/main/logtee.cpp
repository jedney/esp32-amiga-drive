// logtee.cpp - see logtee.h.
//
// The ring is guarded by one FreeRTOS mutex, held only to copy a line in or out. Nothing here
// ever waits long for it: a line that can't get the lock within LOCK_MS is dropped (and
// counted), so a busy reader can never hold up the USB protocol task or a logging task.
#include "logtee.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <stdio.h>
#include <string.h>

#include "app.h"

namespace logtee {

namespace {

constexpr size_t RING_BYTES = 64 * 1024;
constexpr size_t MAX_LINE = 256;  // a longer console line is split
constexpr TickType_t LOCK_TICKS = pdMS_TO_TICKS(20);

SemaphoreHandle_t mtx;
logring::Ring *ring;
std::vector<std::function<void(const logring::Line &)>> listeners;
uint32_t droppedLines;

// A console line being assembled, per task (a few tasks print: main, storage, gw at start).
struct Partial {
  TaskHandle_t task;
  size_t n;
  char buf[MAX_LINE];
};
Partial partial[4];

// ESP-IDF log capture: one static buffer, claimed with a flag under a spinlock; a line that
// arrives while it is in use (another task logging at the same moment) is dropped from the ring
// (the UART still shows it).
portMUX_TYPE sysSpin = portMUX_INITIALIZER_UNLOCKED;
bool sysBusy;
char sysBuf[MAX_LINE];
vprintf_like_t prevVprintf;

TaskHandle_t volatile quietTask;

bool canLock() { return !xPortInIsrContext() && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING; }

struct Lock {
  bool ok;
  Lock() : ok(mtx && canLock() && xSemaphoreTake(mtx, LOCK_TICKS) == pdTRUE) {
    if (!ok) droppedLines++;  // racy count, diagnostics only
  }
  ~Lock() {
    if (ok) xSemaphoreGive(mtx);
  }
};

// With the lock held.
void appendLocked(logring::Src src, char level, const char *text, size_t len) {
  const uint32_t ms = millis();
  const uint32_t seq = ring->append(ms, src, level, text, len);
  if (listeners.empty()) return;
  logring::Line l;
  l.seq = seq;
  l.ms = ms;
  l.src = src;
  l.level = level;
  l.text = text;
  l.len = len;
  for (auto &fn : listeners) fn(l);
}

void consoleLine(const char *text, size_t len) {
  const bool evt = len >= 5 && !memcmp(text, "[evt]", 5);
  appendLocked(evt ? logring::Src::Evt : logring::Src::Console, 'I', text, len);
}

int sysVprintf(const char *fmt, va_list ap) {
  bool mine = false;
  if (ring && canLock()) {
    portENTER_CRITICAL(&sysSpin);
    if (!sysBusy) sysBusy = mine = true;
    portEXIT_CRITICAL(&sysSpin);
  }
  if (mine) {
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(sysBuf, sizeof sysBuf, fmt, ap2);
    va_end(ap2);
    if (n > 0) {
      size_t len = (size_t)n < sizeof sysBuf ? (size_t)n : sizeof sysBuf - 1;
      // Strip colour codes (off in sdkconfig, but harmless) and line ends.
      size_t o = 0;
      for (size_t i = 0; i < len; i++) {
        if (sysBuf[i] == '\033') {
          while (i < len && sysBuf[i] != 'm') i++;
          continue;
        }
        sysBuf[o++] = sysBuf[i];
      }
      while (o && (sysBuf[o - 1] == '\n' || sysBuf[o - 1] == '\r')) o--;
      if (o) {
        const char c = sysBuf[0];
        const char level = c == 'E' || c == 'W' || c == 'I' || c == 'D' || c == 'V' ? c : 'I';
        Lock l;
        if (l.ok) appendLocked(logring::Src::Sys, level, sysBuf, o);
      }
    }
    portENTER_CRITICAL(&sysSpin);
    sysBusy = false;
    portEXIT_CRITICAL(&sysSpin);
  }
  return prevVprintf ? prevVprintf(fmt, ap) : vprintf(fmt, ap);
}

}  // namespace

void begin() {
  if (ring) return;
  void *mem = heap_caps_malloc(RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  size_t bytes = RING_BYTES;
  if (!mem) {
    bytes = 8 * 1024;  // no PSRAM: a small ring in internal RAM
    mem = malloc(bytes);
  }
  if (!mem) return;
  mtx = xSemaphoreCreateMutex();
  ring = new logring::Ring(mem, bytes, 1024);
  prevVprintf = esp_log_set_vprintf(sysVprintf);
}

Quiet::Quiet() { quietTask = xTaskGetCurrentTaskHandle(); }
Quiet::~Quiet() { quietTask = nullptr; }

void consoleText(const char *s, size_t n) {
  if (!ring || quietTask == xTaskGetCurrentTaskHandle()) return;
  Lock l;
  if (!l.ok) return;
  const TaskHandle_t me = xTaskGetCurrentTaskHandle();
  Partial *p = nullptr;
  for (Partial &x : partial)
    if (x.task == me) p = &x;
  if (!p)
    for (Partial &x : partial)
      if (!x.task) p = &x;
  if (!p) {  // more tasks than slots: take the first slot over, ending its line
    p = &partial[0];
    if (p->n) consoleLine(p->buf, p->n);
    p->n = 0;
  }
  p->task = me;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '\n' || p->n == MAX_LINE) {
      consoleLine(p->buf, p->n);
      p->n = 0;
      if (s[i] == '\n') continue;
    }
    if (s[i] != '\r') p->buf[p->n++] = s[i];
  }
  if (!p->n) p->task = nullptr;  // line complete: free the slot
}

void append(logring::Src src, char level, const char *text, size_t len) {
  if (!ring) return;
  Lock l;
  if (l.ok) appendLocked(src, level, text, len);
}

void onLine(std::function<void(const logring::Line &)> fn) {
  if (!ring) return;
  Lock l;
  if (l.ok) listeners.push_back(std::move(fn));
}

logring::ReadResult read(uint32_t sinceSeq, size_t maxBytes, const std::function<void(const logring::Line &)> &cb) {
  logring::ReadResult r;
  r.lastSeq = sinceSeq;
  if (!ring) return r;
  Lock l;
  if (l.ok) r = ring->read(sinceSeq, maxBytes, cb);
  return r;
}

uint32_t lastSeq() {
  if (!ring) return 0;
  Lock l;
  return l.ok ? ring->lastSeq() : 0;
}

std::vector<std::string> tail(size_t n, bool *gap) {
  std::vector<std::string> out;
  if (gap) *gap = false;
  if (!ring) return out;
  Lock l;
  if (!l.ok) return out;
  const uint32_t last = ring->lastSeq();
  const uint32_t since = last > n ? last - (uint32_t)n : 0;
  const logring::ReadResult r = ring->read(since, SIZE_MAX, [&](const logring::Line &x) {
    char head[48];
    snprintf(head, sizeof head, "%6lu %8lu ms  %-7s  ", (unsigned long)x.seq, (unsigned long)x.ms,
             logring::srcName(x.src));
    out.push_back(std::string(head) + std::string(x.text, x.len));
  });
  if (gap) *gap = r.gap;
  return out;
}

}  // namespace logtee
