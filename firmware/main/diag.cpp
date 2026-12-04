// diag.cpp - see diag.h.
#include "diag.h"

#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_timer.h>
#include <stdlib.h>

#include <algorithm>
#include <atomic>
#include <vector>

#include "app.h"
#include "console.h"
#include "gw_device.h"

namespace diag {

namespace {

constexpr uint32_t LATE_US = 5000;  // a pass normally takes a little over 2 ms

// The main loop writes these (resetWanted is set by any task); any task reads them.
std::atomic<uint32_t> maxGapUs{0}, lateGaps{0}, passes{0};
std::atomic<bool> resetWanted{false};

// What each step took: its longest time, when that ended (uptime) and how often it was over LATE_US.
constexpr const char *STEP_NAMES[] = {"console", "button", "media",  "library",    "rfid", "touch",
                                      "host",    "events", "status LED", "drive light", "sleep"};
constexpr size_t STEPS = (size_t)Step::Count;
static_assert(sizeof(STEP_NAMES) / sizeof(STEP_NAMES[0]) == STEPS);
struct StepStat {
  std::atomic<uint32_t> maxUs{0}, atMs{0}, late{0};
};
StepStat stepStats[STEPS];
int64_t stepFrom = 0;  // main loop only

void heapLine(console::Out &out, const char *name, uint32_t caps) {
  out.printf("  %-9s %8u free  %8u minimum  %8u largest block\n", name, (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
}

// A snapshot of every task. Sized with room for tasks made between the two calls; empty if not.
std::vector<TaskStatus_t> tasks(configRUN_TIME_COUNTER_TYPE *total) {
  std::vector<TaskStatus_t> v(uxTaskGetNumberOfTasks() + 8);
  v.resize(uxTaskGetSystemState(v.data(), v.size(), total));
  return v;
}

void printTasks(console::Out &out) {
  std::vector<TaskStatus_t> v = tasks(nullptr);
  std::sort(v.begin(), v.end(), [](const TaskStatus_t &a, const TaskStatus_t &b) {
    return a.uxCurrentPriority > b.uxCurrentPriority;
  });
  out.println("task              core  prio  stack unused (bytes)");
  for (const TaskStatus_t &t : v) {
    const BaseType_t core = xTaskGetCoreID(t.xHandle);
    out.printf("  %-16s %3s  %4u  %-8s %6u\n", t.pcTaskName, core == 0 ? "0" : core == 1 ? "1" : "any",
               (unsigned)t.uxCurrentPriority, esp_ptr_external_ram(t.pxStackBase) ? "PSRAM" : "internal",
               (unsigned)t.usStackHighWaterMark);
  }
}

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
// Each task's share of one core over `seconds` (profile builds only: sdkconfig.profile).
void printCpu(console::Out &out, uint32_t seconds) {
  configRUN_TIME_COUNTER_TYPE t0 = 0, t1 = 0;
  const std::vector<TaskStatus_t> a = tasks(&t0);
  delay(seconds * 1000);
  const std::vector<TaskStatus_t> b = tasks(&t1);
  const configRUN_TIME_COUNTER_TYPE span = t1 - t0;
  if (!span) return;
  out.printf("CPU over %lu s, %% of one core:\n", (unsigned long)seconds);
  for (const TaskStatus_t &y : b)
    for (const TaskStatus_t &x : a) {
      if (x.xTaskNumber != y.xTaskNumber) continue;
      const configRUN_TIME_COUNTER_TYPE used = y.ulRunTimeCounter - x.ulRunTimeCounter;
      out.printf("  %-16s %6.2f\n", y.pcTaskName, 100.0 * (double)used / (double)span);
    }
}
#endif

bool cmdMem(const console::Args &a, console::Out &out) {
  if (a.size() == 2 && a[1] == "reset") {
    resetWanted = true;
    out.println("mem: the main-loop measurement starts again");
    return true;
  }
  if (a.size() == 2 && a[1] == "loop") {
    out.printf("main loop steps (up %lu ms); times include tasks that interrupted the step:\n",
               (unsigned long)millis());
    for (size_t i = 0; i < STEPS; i++)
      out.printf("  %-11s longest %8.1f ms (ended at %lu ms), %lu over %lu ms\n", STEP_NAMES[i],
                 stepStats[i].maxUs.load() / 1000.0, (unsigned long)stepStats[i].atMs.load(),
                 (unsigned long)stepStats[i].late.load(), (unsigned long)(LATE_US / 1000));
    return true;
  }
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
  if (a.size() >= 2 && a[1] == "cpu") {
    const int s = a.size() > 2 ? atoi(a[2].c_str()) : 5;
    if (s < 1 || s > 60) return false;
    printCpu(out, (uint32_t)s);
    return true;
  }
#endif
  if (a.size() != 1) return false;
  out.println("heap (bytes):");
  heapLine(out, "internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  heapLine(out, "DMA", MALLOC_CAP_DMA);
  heapLine(out, "PSRAM", MALLOC_CAP_SPIRAM);
  printTasks(out);
  out.printf("main loop: %lu passes, longest gap %.1f ms, %lu over %lu ms\n", (unsigned long)passes.load(),
             maxGapUs.load() / 1000.0, (unsigned long)lateGaps.load(), (unsigned long)(LATE_US / 1000));
  gwdev::printPlacement(out);
  return true;
}

}  // namespace

void loopPass() {
  static int64_t last = 0;
  const int64_t now = esp_timer_get_time();
  // The pass that ran `mem reset` isn't counted: only the passes after it.
  if (resetWanted.exchange(false)) {
    maxGapUs = 0;
    lateGaps = 0;
    passes = 0;
    for (StepStat &s : stepStats) {
      s.maxUs = 0;
      s.atMs = 0;
      s.late = 0;
    }
  } else if (last) {
    const uint32_t gap = (uint32_t)(now - last);
    if (gap > maxGapUs.load()) maxGapUs = gap;
    if (gap > LATE_US) lateGaps++;
    passes++;
  }
  last = now;
  stepFrom = now;
}

void stepDone(Step s) {
  const int64_t now = esp_timer_get_time();
  const uint32_t took = (uint32_t)(now - stepFrom);
  StepStat &t = stepStats[(size_t)s];
  if (took > t.maxUs.load()) {
    t.maxUs = took;
    t.atMs = (uint32_t)(now / 1000);
  }
  if (took > LATE_US) t.late++;
  stepFrom = now;
}

void begin() {
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
  const char *usage = "[reset|loop|cpu [seconds]]";
#else
  const char *usage = "[reset|loop]";
#endif
  console::add({"mem", usage, "free memory, each task's unused stack, the main loop's longest gap",
                "How much memory is free, and how close each part of the firmware is to its limits.",
                "diagnostics", console::SLOW, cmdMem});
}

}  // namespace diag
