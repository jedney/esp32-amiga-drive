// EventLog.cpp - see EventLog.h.
#include "EventLog.h"

#include <stdarg.h>
#include <stdio.h>

namespace evlog {

namespace {

struct Out {
  char *p;
  size_t n, len = 0;
  void add(const char *fmt, ...) {
    if (len + 1 >= n) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(p + len, n - len, fmt, ap);
    va_end(ap);
    if (w > 0) len += (size_t)w < n - len ? (size_t)w : n - len - 1;
  }
};

const char *const NAMES[] = {"SELECT",   "DESELECT",    "MOTOR",  "SEEK",   "HEAD",   "READFLUX",
                             "WRITEFLUX", "ERASEFLUX",  "NOCLICKSTEP", "DSKCHG", "EJECT", "INSERT",
                             "BUTTON",   "RESET",       "BUS",    "WATCHDOG", "COMMS RESET", "PARAMS",
                             "LOAD",     "FLUSH", "ABANDONED", "TAG IN", "TAG OUT"};
static_assert(sizeof(NAMES) / sizeof(NAMES[0]) == (size_t)Type::Count, "one name per event type");

}  // namespace

const char *typeName(Type t) { return t < Type::Count ? NAMES[(int)t] : "?"; }

size_t format(const Event &e, char *out, size_t n) {
  if (!n) return 0;
  out[0] = 0;
  Out o{out, n};
  o.add("[evt] %8lu ms  %s", (unsigned long)e.ms, typeName(e.type));
  switch (e.type) {
    case Type::Select: o.add(" %ld", (long)e.a); break;
    case Type::Motor: o.add(" %s", e.b ? "on" : "off"); break;
    case Type::Seek:
      o.add(" %ld->%ld", (long)e.a, (long)e.b);
      if (e.c != 1 || e.d) o.add(" (%ld step%s", (long)e.c, e.c == 1 ? "" : "s");
      if (e.d) o.add(", %lu.%lu ms/step", (unsigned long)(e.d / 1000), (unsigned long)(e.d % 1000 / 100));
      if (e.c != 1 || e.d) o.add(")");
      break;
    case Type::Head: o.add(" %ld", (long)e.a); break;
    case Type::ReadFlux:
      o.add(" c%ld h%ld %ld.%ld revs %luKB %lums", (long)e.a, (long)e.b, (long)(e.c / 10),
            (long)(e.c % 10), (unsigned long)((e.d + 512) / 1024), (unsigned long)((e.e + 500) / 1000));
      break;
    case Type::WriteFlux: {
      o.add(" c%ld h%ld", (long)e.a, (long)e.b);
      if (e.c) o.add(" status %ld", (long)e.c);
      o.add(" changed sectors");
      if (!e.e) {
        o.add(e.d ? " none" : " none (no AmigaDOS sectors decoded)");
      } else {
        bool first = true;
        for (int s = 0; s < 32; s++)
          if (e.e & (1u << s)) {
            o.add(first ? " %d" : ",%d", s);
            first = false;
          }
      }
      break;
    }
    case Type::EraseFlux: o.add(" c%ld h%ld", (long)e.a, (long)e.b); break;
    case Type::DskChg: o.add(" %s", e.a ? "set" : "clear"); break;
    case Type::Eject: o.add(" %s %ld/%ld", e.name, (long)e.a + 1, (long)e.b); break;
    case Type::Insert:
      o.add(" %s %ld/%ld", e.name, (long)e.a + 1, (long)e.b);
      if (e.c) {
        o.add(" FAILED - drive stays empty");
      } else {
        if (e.detail[0]) o.add("  %s", e.detail);
        if (e.e) o.add(" HD");
        if (e.d) o.add(" (write-protected)");
      }
      break;
    case Type::Button: if (e.a) o.add(" long"); break;
    case Type::BusType: o.add(" %s", e.a == 1 ? "IBM-PC" : e.a == 2 ? "Shugart" : "none"); break;
    case Type::Watchdog: o.add(" (idle: motor off, deselect)"); break;
    case Type::CommsReset: o.add(e.a ? " (USB bus reset: motor off, deselect)" : " (host)"); break;
    case Type::Abandoned:
      o.add(e.a == 1 ? " write: no flux data from the host for 3 s"
            : e.a == 2 ? " sink: no data from the host for 3 s"
                       : " output: the host took nothing for 3 s, dropped");
      break;
    case Type::TagIn:
    case Type::TagOut:
      o.add(" %s (%ld bytes)%s", e.detail, (long)e.a, e.b ? " simulated" : "");
      break;
    case Type::Params:
      o.add(" step %ld us, settle %ld ms, motor %ld ms, watchdog %lu ms", (long)e.a, (long)e.b,
            (long)e.c, (unsigned long)e.d);
      break;
    case Type::Load:
      o.add(" %s", e.detail);
      if (e.c) o.add(" FAILED");
      else o.add(" %ld KB %ld ms", (long)e.a, (long)e.b);
      break;
    case Type::Flush:
      o.add(" %s %ld sector%s %ld ms", e.detail, (long)e.a, e.a == 1 ? "" : "s", (long)e.b);
      if (e.c) o.add(" FAILED - will retry");
      break;
    default: break;
  }
  return o.len;
}

void Stats::apply(const Event &e) {
  events++;
  switch (e.type) {
    case Type::Motor:
      if (e.b && !motorOn) {
        motorOn = true;
        motorStarts++;
        motorOnSinceMs = e.ms;
      } else if (!e.b && motorOn) {
        motorOn = false;
        motorOnTotalMs += (uint32_t)(e.ms - motorOnSinceMs);
      }
      break;
    case Type::Seek: {
      seeks++;
      steps += (uint32_t)e.c;
      const int dir = e.b > e.a ? 1 : e.b < e.a ? -1 : 0;
      if (dir > 0) stepsIn += (uint32_t)e.c;
      if (dir < 0) stepsOut += (uint32_t)e.c;
      if (dir && lastDirection && dir != lastDirection) directionChanges++;
      if (dir) lastDirection = dir;
      if (e.d) lastStepDelayUs = e.d;
      seekTimeUs += e.e;
      cylinder = e.b;
      break;
    }
    case Type::Head: head = e.a; break;
    case Type::ReadFlux:
      reads++;
      readBytes += e.d;
      readTimeUs += e.e;
      break;
    case Type::WriteFlux: {
      writes++;
      for (uint32_t m = e.e; m; m &= m - 1) sectorsWritten++;
      break;
    }
    case Type::EraseFlux: erases++; break;
    case Type::NoClickStep: noClickSteps++; break;
    case Type::DskChg: (e.a ? dskchgSets : dskchgClears)++; break;
    case Type::Eject: ejects++; break;
    case Type::Insert: if (!e.c) inserts++; break;
    case Type::Button: buttonPresses++; break;
    case Type::Reset: resets++; break;
    case Type::Watchdog: watchdogs++; break;
    case Type::CommsReset: commsResets++; break;
    case Type::Abandoned: abandoned++; break;
    case Type::TagIn: tagsIn++; break;
    case Type::TagOut: tagsOut++; break;
    case Type::Params:
      stepDelayUs = (uint32_t)e.a;
      settleMs = (uint32_t)e.b;
      motorDelayMs = (uint32_t)e.c;
      watchdogMs = e.d;
      break;
    case Type::Load:
      if (!e.c) {
        loads++;
        if ((uint32_t)e.b > loadMsMax) loadMsMax = (uint32_t)e.b;
      }
      break;
    case Type::Flush:
      if (e.c) {
        flushFailures++;
      } else {
        flushes++;
        flushedSectors += (uint32_t)e.a;
        flushMsTotal += (uint32_t)e.b;
        if ((uint32_t)e.b > flushMsMax) flushMsMax = (uint32_t)e.b;
      }
      break;
    default: break;
  }
}

uint64_t Stats::motorRunMs(uint32_t nowMs) const {
  return motorOnTotalMs + (motorOn ? (uint32_t)(nowMs - motorOnSinceMs) : 0);
}

}  // namespace evlog
