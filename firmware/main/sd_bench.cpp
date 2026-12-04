// sd_bench.cpp - see sd_bench.h.
//
// Output: one CSV line per result, so runs can be compared by a script.
//   bench,<test>,<bytes>,<io µs>,<MB/s>,<CPU free on core 1, %>
//   bench-lat,<test>,<n>,<min µs>,<p50>,<avg>,<p99>,<max>
// "CPU free" is how much of core 1 (the SD task's core) a priority-0 task could still use while
// the test ran, against an idle baseline: an SPI host that spins while it waits leaves little; a
// host that waits on DMA and interrupts leaves more.
#include "sd_bench.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#include "AdfFormat.h"
#include "app.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"

namespace sdbench {

namespace {

using std::string;
constexpr uint32_t SEC = 512;
constexpr uint32_t ADF = 901120;
constexpr uint32_t TRACK = 11 * SEC;  // one side of a DD track, as media.cpp saves them

// ------------------------------------------------------------------ CPU left over (core 1)
volatile uint32_t spins = 0;
volatile bool spinOn = false;
TaskHandle_t spinTask = nullptr;
double baseRate = 0;  // spins per µs while the bench task sleeps

void spinner(void *) {
  for (;;) {
    if (spinOn) spins = spins + 1;
    else vTaskDelay(pdMS_TO_TICKS(5));
  }
}

int64_t now() { return esp_timer_get_time(); }

struct Meter {
  int64_t t0 = now();
  uint32_t s0 = spins;
  int64_t wall() const { return now() - t0; }
  double freePct() const {
    const int64_t w = wall();
    return baseRate > 0 && w > 0 ? 100.0 * (uint32_t)(spins - s0) / (baseRate * w) : -1;
  }
};

void line(const string &name, uint64_t bytes, int64_t ioUs, const Meter &m) {
  const double mbs = ioUs > 0 ? bytes / 1048576.0 / (ioUs / 1e6) : 0;
  CONSOLE.printf("bench,%s,%llu,%lld,%.3f,%.0f\n", name.c_str(), (unsigned long long)bytes, (long long)ioUs, mbs,
                 m.freePct());
}

void lat(const string &name, std::vector<uint32_t> &v) {
  if (v.empty()) return;
  std::sort(v.begin(), v.end());
  uint64_t sum = 0;
  for (uint32_t x : v) sum += x;
  const size_t n = v.size();
  CONSOLE.printf("bench-lat,%s,%u,%lu,%lu,%lu,%lu,%lu\n", name.c_str(), (unsigned)n, (unsigned long)v[0],
                 (unsigned long)v[n / 2], (unsigned long)(sum / n), (unsigned long)v[std::min(n - 1, n * 99 / 100)],
                 (unsigned long)v[n - 1]);
}

uint32_t rng = 0x12345678;
uint32_t rnd() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng;
}

void fill(uint8_t *b, size_t n, uint32_t seed) {
  uint32_t x = seed * 2654435761u + 0x9E3779B9u;
  if (!x) x = 1;
  for (size_t i = 0; i + 4 <= n; i += 4) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    memcpy(b + i, &x, 4);
  }
}

string kb(uint32_t bytes) { return bytes >= 1024 ? std::to_string(bytes / 1024) + "k" : std::to_string(bytes); }

// ------------------------------------------------------------------ file system tests
bool seqFile(const string &path, uint8_t *buf, uint32_t chunk, uint32_t total, const char *tag) {
  std::vector<uint32_t> wl, rl;
  wl.reserve(total / chunk);
  rl.reserve(total / chunk);
  {
    Meter m;
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    bool ok = true;
    for (uint32_t off = 0; ok && off < total; off += chunk) {
      const int64_t t = now();
      ok = write(fd, buf, chunk) == (ssize_t)chunk;
      wl.push_back((uint32_t)(now() - t));
    }
    ok = fsync(fd) == 0 && ok;
    ok = close(fd) == 0 && ok;
    if (!ok) return false;
    line(string("fat-write-") + tag + "-" + kb(chunk), total, m.wall(), m);
  }
  lat(string("fat-write-") + tag + "-" + kb(chunk), wl);
  {
    Meter m;
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    bool ok = true;
    for (uint32_t off = 0; ok && off < total; off += chunk) {
      const int64_t t = now();
      ok = read(fd, buf, chunk) == (ssize_t)chunk;
      rl.push_back((uint32_t)(now() - t));
    }
    close(fd);
    if (!ok) return false;
    line(string("fat-read-") + tag + "-" + kb(chunk), total, m.wall(), m);
  }
  lat(string("fat-read-") + tag + "-" + kb(chunk), rl);
  return true;
}

bool fatTests(const string &dir, uint8_t *ps, bool quick) {
  const string path = dir + "/.bench_seq";
  const uint32_t total = quick ? (1u << 20) : (4u << 20);
  bool ok = true;
  for (uint32_t chunk : {512u, 4096u, 32768u, 131072u}) ok = ok && seqFile(path, ps, chunk, total, "psram");
  // The same from internal DMA-capable RAM: no bounce buffer in the driver.
  if (uint8_t *in = (uint8_t *)heap_caps_malloc(32768, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)) {
    memcpy(in, ps, 32768);
    ok = ok && seqFile(path, in, 32768, total, "dma");
    heap_caps_free(in);
  }
  unlink(path.c_str());
  if (!ok) CONSOLE.println("bench,error,fat sequential test failed");
  return ok;
}

// Whole images, as uploads (.part, fsync, rename) and inserts (one read) do; then saves of
// tracks into the open image, as media.cpp does (one write of the span, fsync).
bool adfTests(const string &dir, uint8_t *ps, bool quick) {
  const int n = quick ? 2 : 5;
  std::vector<uint32_t> wl, rl;
  bool ok = true;
  {
    Meter m;
    for (int i = 0; ok && i < n; i++) {
      const string part = dir + "/.bench_adf" + std::to_string(i) + ".part";
      const string adf = dir + "/.bench_adf" + std::to_string(i) + ".adf";
      unlink(adf.c_str());
      const int64_t t = now();
      int fd = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      ok = fd >= 0 && write(fd, ps, ADF) == (ssize_t)ADF;
      if (fd >= 0) ok = fsync(fd) == 0 && close(fd) == 0 && ok;
      ok = ok && rename(part.c_str(), adf.c_str()) == 0;
      wl.push_back((uint32_t)(now() - t));
    }
    if (ok) line("adf-write", (uint64_t)ADF * n, m.wall(), m);
  }
  lat("adf-write", wl);
  {
    Meter m;
    for (int i = 0; ok && i < n; i++) {
      const string adf = dir + "/.bench_adf" + std::to_string(i) + ".adf";
      const int64_t t = now();
      int fd = open(adf.c_str(), O_RDONLY);
      ok = fd >= 0 && read(fd, ps, ADF) == (ssize_t)ADF;
      if (fd >= 0) close(fd);
      rl.push_back((uint32_t)(now() - t));
    }
    if (ok) line("adf-read", (uint64_t)ADF * n, m.wall(), m);
  }
  lat("adf-read", rl);
  if (ok) {
    const string adf = dir + "/.bench_adf0.adf";
    int fd = open(adf.c_str(), O_WRONLY);
    ok = fd >= 0;
    struct Case {
      const char *name;
      uint32_t tracks;
      int count;
    };
    for (const Case c : {Case{"save-1track", 1, quick ? 10 : 50}, Case{"save-10track", 10, quick ? 5 : 20},
                         Case{"save-disk", 160, quick ? 2 : 5}}) {
      std::vector<uint32_t> sl;
      Meter m;
      for (int i = 0; ok && i < c.count; i++) {
        const uint32_t first = c.tracks >= 160 ? 0 : rnd() % (160 - c.tracks);
        const uint32_t len = c.tracks * TRACK;
        const int64_t t = now();
        ok = lseek(fd, (off_t)first * TRACK, SEEK_SET) == (off_t)first * TRACK && write(fd, ps, len) == (ssize_t)len &&
             fsync(fd) == 0;
        sl.push_back((uint32_t)(now() - t));
      }
      if (ok) line(c.name, (uint64_t)c.tracks * TRACK * c.count, m.wall(), m);
      lat(c.name, sl);
    }
    if (fd >= 0) close(fd);
  }
  for (int i = 0; i < n; i++) unlink((dir + "/.bench_adf" + std::to_string(i) + ".adf").c_str());
  if (!ok) CONSOLE.println("bench,error,adf test failed");
  return ok;
}

// Many small files (label thumbnails, the library rescan's directory walks).
bool smallFiles(const string &dir, uint8_t *ps, bool quick) {
  const int n = quick ? 30 : 100;
  const string d = dir + "/.bench_small";
  mkdir(d.c_str(), 0775);
  auto name = [&](int i) { return d + "/f" + std::to_string(i) + ".bin"; };
  bool ok = true;
  std::vector<uint32_t> l;
  auto stage = [&](const char *tag, uint64_t bytes, auto fn) {
    l.clear();
    Meter m;
    for (int i = 0; ok && i < n; i++) {
      const int64_t t = now();
      ok = fn(i);
      l.push_back((uint32_t)(now() - t));
    }
    if (ok) line(tag, bytes, m.wall(), m);
    lat(tag, l);
  };
  stage("small-create-4k", (uint64_t)n * 4096, [&](int i) {
    int fd = open(name(i).c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    const bool w = write(fd, ps, 4096) == 4096;
    return close(fd) == 0 && w;
  });
  stage("small-stat", 0, [&](int i) {
    struct stat s;
    return stat(name(i).c_str(), &s) == 0 && s.st_size == 4096;
  });
  if (ok) {
    Meter m;
    int count = 0;
    if (DIR *dp = opendir(d.c_str())) {
      while (readdir(dp)) count++;
      closedir(dp);
    }
    ok = count >= n;
    line("small-readdir", 0, m.wall(), m);
  }
  stage("small-read-4k", (uint64_t)n * 4096, [&](int i) {
    int fd = open(name(i).c_str(), O_RDONLY);
    if (fd < 0) return false;
    const bool r = read(fd, ps, 4096) == 4096;
    close(fd);
    return r;
  });
  stage("small-unlink", 0, [&](int i) { return unlink(name(i).c_str()) == 0; });
  for (int i = 0; i < n; i++) unlink(name(i).c_str());
  rmdir(d.c_str());
  if (!ok) CONSOLE.println("bench,error,small file test failed");
  return ok;
}

// ------------------------------------------------------------------ raw sectors
// The longest run of contiguous clusters at the start of `fatPath`: its first card sector and
// its length in sectors (0 if it can't tell).
uint32_t contiguous(const string &fatPath, uint32_t size, uint32_t &lba0) {
  FIL *f = (FIL *)calloc(1, sizeof(FIL));
  if (!f) return 0;
  uint32_t secs = 0;
  if (f_open(f, fatPath.c_str(), FA_READ) == FR_OK) {
    FATFS *fs = f->obj.fs;
#if FF_MAX_SS != FF_MIN_SS
    const uint32_t ss = fs->ssize;
#else
    const uint32_t ss = FF_MAX_SS;
#endif
    const DWORD sclust = f->obj.sclust;
    const uint32_t bcs = fs->csize * ss;
    if (ss == SEC && sclust >= 2) {
      uint32_t k = 1;
      for (; (uint64_t)k * bcs < size; k++) {
        if (f_lseek(f, (FSIZE_t)k * bcs + 1) != FR_OK || f->clust != sclust + k) break;
      }
      lba0 = (uint32_t)(fs->database + (LBA_t)(sclust - 2) * fs->csize);
      secs = k * fs->csize;
    }
    f_close(f);
  }
  free(f);
  return secs;
}

bool rawTests(sdmmc_card_t *card, const string &dir, const string &fatDir, uint8_t *ps, bool quick) {
  const uint32_t size = quick ? (4u << 20) : (16u << 20);
  const string path = dir + "/.bench_raw";
  {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool ok = fd >= 0;
    for (uint32_t off = 0; ok && off < size; off += 131072) ok = write(fd, ps, 131072) == 131072;
    if (fd >= 0) ok = fsync(fd) == 0 && close(fd) == 0 && ok;
    if (!ok) {
      CONSOLE.println("bench,error,raw test file couldn't be made");
      return false;
    }
  }
  uint32_t lba0 = 0;
  const uint32_t region = std::min(contiguous(fatDir + "/.bench_raw", size, lba0), size / SEC);
  CONSOLE.printf("bench-info,raw region,lba %lu,%lu sectors\n", (unsigned long)lba0, (unsigned long)region);
  uint8_t *in = (uint8_t *)heap_caps_malloc(65536, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  bool ok = region >= 2048 && in;  // at least 1 MB
  if (!ok) CONSOLE.println("bench,error,no contiguous region or buffer for the raw tests");
  if (ok) memcpy(in, ps, 65536);
  const uint32_t span = region / 128 * 128;
  auto seq = [&](bool wr, uint32_t n, uint32_t total, uint8_t *buf, const char *tag) {
    std::vector<uint32_t> l;
    Meter m;
    int64_t io = 0;
    for (uint32_t s = 0; ok && s < total / SEC; s += n) {
      const uint32_t lba = lba0 + s % span;
      const int64_t t = now();
      ok = (wr ? sdmmc_write_sectors(card, buf, lba, n) : sdmmc_read_sectors(card, buf, lba, n)) == ESP_OK;
      const int64_t d = now() - t;
      io += d;
      l.push_back((uint32_t)d);
    }
    const string name = string(wr ? "raw-write-" : "raw-read-") + tag + "-" + kb(n * SEC);
    if (ok) line(name, total, io, m);
    lat(name, l);
  };
  auto randOps = [&](bool wr, uint32_t n, int count) {
    std::vector<uint32_t> l;
    Meter m;
    int64_t io = 0;
    for (int i = 0; ok && i < count; i++) {
      const uint32_t lba = lba0 + (rnd() % (span / n)) * n;
      const int64_t t = now();
      ok = (wr ? sdmmc_write_sectors(card, in, lba, n) : sdmmc_read_sectors(card, in, lba, n)) == ESP_OK;
      const int64_t d = now() - t;
      io += d;
      l.push_back((uint32_t)d);
    }
    const string name = string(wr ? "raw-randwrite-" : "raw-randread-") + kb(n * SEC);
    if (ok) line(name, (uint64_t)count * n * SEC, io, m);
    lat(name, l);
  };
  const uint32_t mb = quick ? (1u << 20) : (4u << 20);
  for (uint32_t n : {1u, 8u, 64u, 128u}) seq(false, n, n == 1 ? mb / 4 : mb, in, "dma");
  seq(false, 64, mb, ps, "psram");
  for (uint32_t n : {1u, 8u, 64u, 128u}) seq(true, n, n == 1 ? mb / 8 : n == 8 ? mb / 2 : mb, in, "dma");
  seq(true, 64, mb, ps, "psram");
  randOps(false, 1, quick ? 100 : 500);
  randOps(false, 8, quick ? 100 : 500);
  randOps(true, 1, quick ? 50 : 200);
  randOps(true, 8, quick ? 50 : 200);
  // Integrity: every sector of the span written with its own pattern, read back, compared.
  if (ok) {
    const uint32_t secs = std::min(span, mb / SEC);
    bool same = true;
    for (uint32_t s = 0; ok && s < secs; s += 128) {
      for (uint32_t k = 0; k < 128; k++) fill(in + k * SEC, SEC, lba0 + s + k);
      ok = sdmmc_write_sectors(card, in, lba0 + s, 128) == ESP_OK;
    }
    for (uint32_t s = 0; ok && same && s < secs; s += 128) {
      ok = sdmmc_read_sectors(card, in, lba0 + s, 128) == ESP_OK;
      for (uint32_t k = 0; ok && k < 128 && same; k++) {
        fill(ps, SEC, lba0 + s + k);
        same = memcmp(ps, in + k * SEC, SEC) == 0;
        if (!same) CONSOLE.printf("bench,error,sector %lu differs\n", (unsigned long)(lba0 + s + k));
      }
    }
    CONSOLE.printf("bench,integrity,%lu,0,0,%s\n", (unsigned long)secs * SEC, ok && same ? "PASS" : "FAIL");
    ok = ok && same;
  }
  heap_caps_free(in);
  unlink(path.c_str());
  if (!ok) CONSOLE.println("bench,error,raw test failed");
  return ok;
}

}  // namespace

bool run(sdmmc_card_t *card, const string &dir, const string &fatDir, bool quick, int khz) {
  const int64_t t0 = now();
  if (!spinTask) xTaskCreatePinnedToCoreWithCaps(spinner, "benchspin", 2048, nullptr, 0, &spinTask, 1,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint8_t *ps = (uint8_t *)heap_caps_malloc(ADF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!ps) {
    CONSOLE.println("bench,error,out of memory");
    return false;
  }
  for (uint32_t off = 0; off < ADF; off += 4096) fill(ps + off, 4096, off / 4096);
  rng = 0x12345678;
  spinOn = true;
  {
    const uint32_t s0 = spins;
    const int64_t c0 = now();
    vTaskDelay(pdMS_TO_TICKS(500));
    baseRate = (uint32_t)(spins - s0) / (double)(now() - c0);
  }
  CONSOLE.printf("bench-info,start,%d kHz,%s,calibration %.2f spins/us\n", khz, quick ? "quick" : "full", baseRate);
  bool ok = fatTests(dir, ps, quick);
  ok = adfTests(dir, ps, quick) && ok;
  ok = smallFiles(dir, ps, quick) && ok;
  ok = rawTests(card, dir, fatDir, ps, quick) && ok;
  spinOn = false;
  heap_caps_free(ps);
  CONSOLE.printf("bench-info,end,%s,%.1f s\n", ok ? "PASS" : "FAIL", (now() - t0) / 1e6);
  return ok;
}

}  // namespace sdbench
