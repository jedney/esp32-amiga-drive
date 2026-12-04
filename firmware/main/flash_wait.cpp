// flash_wait.cpp - lets other tasks run during long flash work.
//
// A task that writes a lot to the flash (a web worker, priority 4) kept core 1 almost to itself:
// ~95 % of it, while the main loop (priority 1: the LEDs, the button, the touch logo) got under
// 0.1 % and stopped for up to 4.8 s during an upload. docs/DESIGN.md §6. Two things did it:
//
// - Erases. Erasing a 4 KB block takes the chip about 30 ms, and ESP-IDF waits by reading the
//   chip's status over and over. Its own pause (a tick, at most once a block) leaves the
//   lower-priority tasks too little time. The chip carries on by itself, so once a wait has lasted
//   SPIN_US the task sleeps a tick between status reads. Shorter waits (nearly every page write)
//   are IDF's, unchanged.
// - Long runs of short reads with no waiting at all (60-100 ms, about 270-460 reads; probably
//   LittleFS looking for free blocks). A task above the main loop's priority pauses after each
//   READ_RUN_US of reading. The storage task (priority 1: it loads and saves the disks) never
//   does: it already shares the CPU with the main loop.
//
// The linker sends the chip drivers' waits and esp_partition_read here (--wrap, main/CMakeLists.txt).
// The caller holds only locks a task may hold while it sleeps. Check this after an IDF update.
#include <esp_attr.h>
#include <esp_flash_chips/spi_flash_chip_generic.h>
#include <esp_partition.h>
#include <esp_private/cache_utils.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>

namespace {

constexpr uint32_t SPIN_US = 1000;
constexpr uint32_t READ_RUN_US = 10000;
constexpr TickType_t READ_PAUSE = 2;       // 1-2 ms
constexpr UBaseType_t MAIN_PRIORITY = 1;   // the main loop's (main.cpp)

// Time spent reading since the last sleep here, by the tasks above MAIN_PRIORITY together. If two
// read at once, a pause only comes sooner.
std::atomic<uint32_t> readUs{0};

// Early boot, an interrupt, a critical section, the cache or the scheduler off, a panic: never sleep.
// (Turning the cache off suspends the scheduler too.)
inline IRAM_ATTR bool canSleep() {
  return !xPortInIsrContext() && xPortCanYield() && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING &&
         spi_flash_cache_enabled();
}

}  // namespace

extern "C" {

esp_err_t __real_spi_flash_chip_generic_wait_idle(esp_flash_t *chip, uint32_t timeout_us);
esp_err_t __real_esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t n);

// In IRAM, like the function it replaces: it can run with the cache off.
IRAM_ATTR esp_err_t __wrap_spi_flash_chip_generic_wait_idle(esp_flash_t *chip, uint32_t timeout_us) {
  if (timeout_us <= SPIN_US || !canSleep()) return __real_spi_flash_chip_generic_wait_idle(chip, timeout_us);
  esp_err_t e = __real_spi_flash_chip_generic_wait_idle(chip, SPIN_US);
  const int64_t from = esp_timer_get_time();
  while (e == ESP_ERR_TIMEOUT) {
    // IDF's timeout counts only its delays, not the status reads between them, so it lasts longer
    // than it says. This one is twice as long, so it never ends sooner.
    if (timeout_us != (uint32_t)ESP_FLASH_CHIP_GENERIC_NO_TIMEOUT &&
        esp_timer_get_time() - from > 2 * (int64_t)timeout_us)
      break;
    vTaskDelay(1);
    readUs = 0;
    e = __real_spi_flash_chip_generic_wait_idle(chip, 0);  // reads the status once
  }
  return e;
}

// After the read, so none of the flash driver's locks are held (the file system's may be).
esp_err_t __wrap_esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t n) {
  if (!canSleep() || uxTaskPriorityGet(nullptr) <= MAIN_PRIORITY) return __real_esp_partition_read(p, off, dst, n);
  const int64_t from = esp_timer_get_time();
  const esp_err_t e = __real_esp_partition_read(p, off, dst, n);
  const uint32_t us = (uint32_t)(esp_timer_get_time() - from);
  if (readUs.fetch_add(us) + us >= READ_RUN_US) {
    vTaskDelay(READ_PAUSE);
    readUs = 0;
  }
  return e;
}

}  // extern "C"
