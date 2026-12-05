// drive_log.cpp - see drive_log.h.
#include "drive_log.h"

#include <string.h>

#include <new>

#include "app.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "console.h"
#include "settings_nvs.h"
#include "sound.h"

namespace eventlog {

namespace {

SemaphoreHandle_t mtx;
using EventQueue = evlog::Queue<128>;
EventQueue *queue;  // 12.8 KB, in PSRAM (internal RAM if PSRAM has none); made before mtx
evlog::Stats counters;
volatile Trace traceLevel = Trace::Off;
EXT_RAM_BSS_ATTR uint32_t lastRead[MAP_TRACKS], lastWrite[MAP_TRACKS];  // millis() | 1, 0 = never (under mtx)
constexpr int MAX_LISTENERS = 4;
Listener listeners[MAX_LISTENERS];
int nListeners = 0;

void noteTrack(const evlog::Event &e) {
  using T = evlog::Type;
  if (e.type != T::ReadFlux && e.type != T::WriteFlux) return;
  const int t = e.a * 2 + e.b;
  if (e.a < 0 || e.b < 0 || e.b > 1 || t >= MAP_TRACKS) return;
  (e.type == T::ReadFlux ? lastRead : lastWrite)[t] = millis() | 1;
}

// "on" hides the host's idle disk-change polling: select/deselect pairs and NoClickSteps that
// cleared nothing. "all" prints everything. The counters always see every event.
bool shown(const evlog::Event &e) {
  if (traceLevel == Trace::All) return true;
  if (traceLevel == Trace::Off) return false;
  using T = evlog::Type;
  return !(e.type == T::Select || e.type == T::Deselect || (e.type == T::NoClickStep && !e.a));
}

struct Lock {
  Lock() { if (mtx) xSemaphoreTake(mtx, portMAX_DELAY); }  // no mtx: nothing is ever written
  ~Lock() { if (mtx) xSemaphoreGive(mtx); }
};

bool cmdStats(const console::Args &, console::Out &out) {
  printStats(out);
  return true;
}

}  // namespace

void begin() {
  // The queue goes to PSRAM: internal RAM is short, and an event is copied in under mtx either way.
  void *mem = heap_caps_malloc(sizeof(EventQueue), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!mem) mem = heap_caps_malloc(sizeof(EventQueue), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (mem) {
    queue = new (mem) EventQueue();
    mtx = xSemaphoreCreateMutex();
  } else {  // mtx stays null: post() and service() do nothing
    CONSOLE.println("  ! event log: no memory for its queue; drive operations won't be logged or counted");
  }
  settings::Registry &r = settings::registry();
  r.addGroup({"log", "Log", "What the drive writes to its log.", "log", 80});
  settings::Def d;
  d.key = "log.trace";
  d.label = "Drive operations in the log";
  d.tip = "Write each drive operation (seek, read, write, disk change) to the log. "
          "\"all\" also includes the emulator's constant checks for a disk.";
  d.type = settings::Type::Enum;
  d.def = "off";
  d.options = {{"off", "Off", "Nothing."},
               {"on", "On", "Every operation except the emulator's idle polling."},
               {"all", "All", "Every operation, including idle polling."}};
  d.advanced = true;
  r.add(d);
  r.onChange("log.trace", [](const settings::Def &, const std::string &v) {
    setTrace(v == "all" ? Trace::All : v == "on" ? Trace::On : Trace::Off);
  }, true);
  console::add({"stats", "", "event-log counters: steps, direction changes, motor run time, ...",
                "Counters of everything the drive has done since it started.", "drive", 0, cmdStats});
}

void post(evlog::Type type, int32_t a, int32_t b, int32_t c, uint32_t d, uint32_t e,
          const char *name, const char *detail, uint32_t ms) {
  evlog::Event ev;
  ev.type = type;
  ev.ms = ms ? ms : millis();
  ev.a = a; ev.b = b; ev.c = c; ev.d = d; ev.e = e;
  if (name) strncpy(ev.name, name, sizeof ev.name - 1);
  if (detail) strncpy(ev.detail, detail, sizeof ev.detail - 1);

  soundEvent(type, a, b, c);  // immediately, from the task where it happened
  if (!mtx) return;
  Lock l;
  counters.apply(ev);
  noteTrack(ev);
  queue->push(ev);  // counted as dropped if the console can't keep up
}

void trackAges(uint8_t read[MAP_TRACKS], uint8_t write[MAP_TRACKS], uint8_t cap) {
  const uint32_t now = millis();
  auto age = [&](uint32_t t) -> uint8_t {
    if (!t) return cap;
    const uint32_t s = (now - t) / 1000;
    return s >= cap ? cap : (uint8_t)s;
  };
  Lock l;
  for (int i = 0; i < MAP_TRACKS; i++) {
    read[i] = age(lastRead[i]);
    write[i] = age(lastWrite[i]);
  }
}

void addListener(Listener fn) {
  if (fn && nListeners < MAX_LISTENERS) listeners[nListeners++] = fn;
}

void service() {
  if (!mtx) return;
  for (int i = 0; i < 16; i++) {
    evlog::Event ev;
    uint32_t dropped;
    {
      Lock l;
      dropped = queue->takeDropped();
      if (!queue->pop(ev)) {
        if (dropped && traceLevel != Trace::Off) CONSOLE.printf("[evt] (%lu events not printed: log queue full)\n", (unsigned long)dropped);
        return;
      }
    }
    if (dropped && traceLevel != Trace::Off) CONSOLE.printf("[evt] (%lu events not printed: log queue full)\n", (unsigned long)dropped);
    for (int k = 0; k < nListeners; k++) listeners[k](ev);
    if (!shown(ev)) continue;
    char line[160];
    evlog::format(ev, line, sizeof line);
    CONSOLE.printf("%s\n", line);
  }
}

void setTrace(Trace t) { traceLevel = t; }
Trace trace() { return traceLevel; }

evlog::Stats stats() {
  Lock l;
  return counters;
}

void printStats(console::Out &out) {
  evlog::Stats s = stats();
  const uint32_t now = millis();
  out.printf("events %lu   ejects %lu  inserts %lu  button %lu  dskchg set %lu / clear %lu\n",
                 (unsigned long)s.events, (unsigned long)s.ejects, (unsigned long)s.inserts,
                 (unsigned long)s.buttonPresses, (unsigned long)s.dskchgSets, (unsigned long)s.dskchgClears);
  out.printf("head: cyl %d head %d  seeks %lu  steps %lu (in %lu, out %lu)  direction changes %lu\n",
                 s.cylinder, s.head, (unsigned long)s.seeks, (unsigned long)s.steps, (unsigned long)s.stepsIn,
                 (unsigned long)s.stepsOut, (unsigned long)s.directionChanges);
  out.printf("      last step rate %lu steps/s (%lu us/step), time seeking %lu ms, noclick steps %lu\n",
                 (unsigned long)s.stepsPerSecond(), (unsigned long)s.lastStepDelayUs,
                 (unsigned long)(s.seekTimeUs / 1000), (unsigned long)s.noClickSteps);
  out.printf("motor: %s  starts %lu  run time %lu s\n", s.motorOn ? "on" : "off",
                 (unsigned long)s.motorStarts, (unsigned long)(s.motorRunMs(now) / 1000));
  out.printf("flux: reads %lu (%lu KB, %lu ms streaming)  writes %lu (%lu sectors changed)  erases %lu\n",
                 (unsigned long)s.reads, (unsigned long)(s.readBytes / 1024), (unsigned long)(s.readTimeUs / 1000),
                 (unsigned long)s.writes, (unsigned long)s.sectorsWritten, (unsigned long)s.erases);
  out.printf("host delays (SetParams): step %lu us, settle %lu ms, motor %lu ms, watchdog %lu ms\n",
                 (unsigned long)s.stepDelayUs, (unsigned long)s.settleMs, (unsigned long)s.motorDelayMs,
                 (unsigned long)s.watchdogMs);
  out.printf("controller: resets %lu  comms resets %lu  watchdog stops %lu  abandoned (host gone) %lu\n",
                 (unsigned long)s.resets, (unsigned long)s.commsResets, (unsigned long)s.watchdogs,
                 (unsigned long)s.abandoned);
  out.printf("storage: loads %lu (max %lu ms)  flushes %lu (%lu sectors, max %lu ms, total %lu ms)  "
                 "flush failures %lu\n",
                 (unsigned long)s.loads, (unsigned long)s.loadMsMax, (unsigned long)s.flushes,
                 (unsigned long)s.flushedSectors, (unsigned long)s.flushMsMax,
                 (unsigned long)s.flushMsTotal, (unsigned long)s.flushFailures);
}

}  // namespace eventlog
