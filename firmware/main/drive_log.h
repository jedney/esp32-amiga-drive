// drive_log.h - the drive's event log. Any task may post; posting calls soundEvent()
// at once, updates the counters and queues the event. The loop task prints queued events
// (when trace is on), so a slow UART never holds up the USB protocol task.
#pragma once
#include <stdint.h>

#include "EventLog.h"
#include "app.h"

namespace eventlog {

// Registers the log.trace setting and the `stats` command: call after settings::begin().
void begin();

// ms = 0: stamp with the current time. Otherwise it is the operation's start time.
void post(evlog::Type type, int32_t a = 0, int32_t b = 0, int32_t c = 0, uint32_t d = 0,
          uint32_t e = 0, const char *name = nullptr, const char *detail = nullptr, uint32_t ms = 0);

void service();  // call from loop(): prints what's queued

// Off: print nothing. On: everything except the host's idle polling (select/deselect, NoClickSteps
// that changed nothing). All: every event.
enum class Trace : uint8_t { Off, On, All };
void setTrace(Trace t);
Trace trace();

evlog::Stats stats();
void printStats(console::Out &out);

}  // namespace eventlog
