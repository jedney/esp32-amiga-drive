// catalogue.cpp - see catalogue.h and docs/DESIGN.md, "Catalogue".
#include "catalogue.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <atomic>

#include "AdfFormat.h"
#include "app.h"
#include "console.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "web_ws.h"
#include "webui.h"

namespace catalogue {

namespace {

using console::Out;
using std::string;

constexpr esp_partition_subtype_t SUBTYPE = (esp_partition_subtype_t)0x40;
constexpr uint32_t PAGE = 0x10000;   // the MMU page: mappings start and end on it
constexpr uint32_t CRC_CHUNK = 0x10000;
constexpr size_t MAX_RESULTS = 50;
constexpr uint32_t MAP_STACK = 3072;  // catmap's stack (internal), bytes

const esp_partition_t *part = nullptr;
SemaphoreHandle_t mapMtx = nullptr;   // one mapping at a time
SemaphoreHandle_t infoMtx = nullptr;  // guards inf
Info inf;
std::atomic<bool> on{false};
uint32_t fileSize = 0, mapLen = 0;
std::atomic<bool> benchRunning{false};

uint32_t since(int64_t t0) { return (uint32_t)(esp_timer_get_time() - t0); }

struct InfoLock {
  InfoLock() { xSemaphoreTake(infoMtx, portMAX_DELAY); }
  ~InfoLock() { xSemaphoreGive(infoMtx); }
};

// The mapping helper. Mapping and unmapping freeze the cache, and IDF then needs the calling task's
// stack in internal RAM (esp_cache_utils.c asserts it). A caller on an internal stack maps itself; one
// on a PSRAM stack hands the map and unmap to the `catmap` task (internal stack), one request at a
// time (the requester holds mapMtx), and waits. The hand-off costs ~35 us each way (0.130: lookups
// 0.158 -> 0.229 ms), so it is only used when needed. Searching the mapped data runs in the caller.
struct MapReq {
  bool unmap;
  uint32_t off, len;
  const void *ptr;
  esp_partition_mmap_handle_t h;
  esp_err_t err;
};
MapReq req;                              // the one slot (under mapMtx)
SemaphoreHandle_t reqSem = nullptr;      // given by the requester
SemaphoreHandle_t doneSem = nullptr;     // given by catmap
TaskHandle_t mapHelper = nullptr;

void doReq() {
  const auto flags = (esp_partition_mmap_flag_t)(ESP_PARTITION_MMAP_DATA | ESP_PARTITION_MMAP_BLOCKS_WRITE);
  if (req.unmap) {
    esp_partition_munmap(req.h);
    req.err = ESP_OK;
  } else {
    req.err = esp_partition_mmap(part, req.off, req.len, flags, &req.ptr, &req.h);
  }
}

void mapTask(void *) {
  for (;;) {
    xSemaphoreTake(reqSem, portMAX_DELAY);
    doReq();
    xSemaphoreGive(doneSem);
  }
}

// Does req here when this task's stack is internal, else in catmap (mapMtx held).
void runReq() {
  volatile uint8_t probe = 0;  // on this task's stack
  if (!esp_ptr_external_ram((const void *)&probe)) return doReq();
  xSemaphoreGive(reqSem);
  xSemaphoreTake(doneSem, portMAX_DELAY);
}

// A mapping of [off, off + len) of the partition, with BLOCKS_WRITE, under mapMtx.
class Map {
public:
  Map(uint32_t off, uint32_t len) {
    if (!part || !mapMtx || !mapHelper || len == 0) return;
    xSemaphoreTake(mapMtx, portMAX_DELAY);
    locked_ = true;
    req = MapReq{false, off, len, nullptr, 0, ESP_FAIL};
    runReq();
    mapped_ = req.err == ESP_OK;
    ptr_ = req.ptr;
    h_ = req.h;
  }
  ~Map() {
    if (mapped_) {
      req = MapReq{true, 0, 0, nullptr, h_, ESP_FAIL};
      runReq();
    }
    if (locked_) xSemaphoreGive(mapMtx);
  }
  Map(const Map &) = delete;
  Map &operator=(const Map &) = delete;
  const uint8_t *ptr() const { return mapped_ ? (const uint8_t *)ptr_ : nullptr; }

private:
  const void *ptr_ = nullptr;
  esp_partition_mmap_handle_t h_ = 0;
  bool locked_ = false, mapped_ = false;
};

// A copy of the KEYS section in PSRAM, or nullptr (search the mapped flash). Changed only while
// holding mapMtx, so a View sees one value for its whole life.
char *keysCopy = nullptr;

// The whole file mapped and opened: valid while it lives. Keep it short (see catalogue.h).
struct View {
  Map m;
  amigadb::Db db;
  bool ok = false;
  View() : m(0, on ? mapLen : 0) {
    ok = m.ptr() && db.open(m.ptr(), fileSize) == amigadb::Status::Ok;
    if (ok && keysCopy) db.useKeys(keysCopy);
  }
};

// Copies the keys into PSRAM (nullptr if there's no room).
char *copyKeys() {
  Map m(0, on ? mapLen : 0);
  amigadb::Db db;
  if (!m.ptr() || db.open(m.ptr(), fileSize) != amigadb::Status::Ok) return nullptr;
  size_t n = 0;
  const uint8_t *k = db.keysSection(&n);
  char *c = (char *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (c) memcpy(c, k, n);
  return c;
}

void setKeysCopy(char *c) {
  xSemaphoreTake(mapMtx, portMAX_DELAY);
  keysCopy = c;
  xSemaphoreGive(mapMtx);
}

// One pass over the keys (strlen per key, no compare): how fast the memory itself is.
uint32_t rawPassUs(bool psram) {
  const int64_t t0 = esp_timer_get_time();
  View v;
  if (!v.ok) return 0;
  size_t n = 0;
  const char *p = psram && keysCopy ? keysCopy : (const char *)v.db.keysSection(&n);
  if (!n) v.db.keysSection(&n);
  size_t keys = 0;
  for (const char *e = p + n; p < e; p += strlen(p) + 1) keys++;
  return keys ? since(t0) : 0;
}


bool copyTitle(const amigadb::Db &db, uint16_t rec, Title &t) {
  amigadb::Entry e;
  if (!db.get(rec, e)) return false;
  t.rec = rec;
  t.id = e.id;
  t.name = e.name;
  t.publisher = e.publisher ? e.publisher : "";
  t.year = e.year;
  t.type = e.type;
  t.discCount = e.discCount;
  return true;
}

void turnOff(const char *why) {
  on = false;
  {
    InfoLock l;
    inf.present = false;
    inf.reason = why;
  }
  webui::setCapability("catalogue", false);
}

string dateText(uint32_t t) {
  if (!t) return "not set";
  time_t tt = (time_t)t;
  struct tm tm;
  gmtime_r(&tt, &tm);
  char b[32];
  strftime(b, sizeof b, "%Y-%m-%d %H:%M UTC", &tm);
  return b;
}

const char *crcText(int c) { return c < 0 ? "not checked yet" : c ? "good" : "BAD"; }

void crcTask(void *) {
  uint32_t ms = 0;
  verify(&ms);
  vTaskDelete(nullptr);
}

// ------------------------------------------------------------------ console

void printTitle(Out &out, const Title &t) {
  out.printf("  %-44s %4s  %-11s  %s%s%s\n", t.name.c_str(), t.year ? std::to_string(t.year).c_str() : "-",
             amigadb::typeName(t.type), t.id.c_str(), t.publisher.empty() ? "" : "  ", t.publisher.c_str());
}

void printStatus(Out &out) {
  const Info i = info();
  if (!i.present) {
    out.printf("catalogue: not installed (%s). Flash it with: idf.py -p COMx amigadb-flash\n", i.reason.c_str());
    return;
  }
  out.printf("catalogue: version %u, %lu titles, %lu disks, %lu images, %lu publishers\n", i.version,
             (unsigned long)i.records, (unsigned long)i.disks, (unsigned long)i.images, (unsigned long)i.publishers);
  out.printf("  built %s; %lu bytes in partition amigadb (%lu at 0x%lx); opened in %lu us\n",
             dateText(i.buildDate).c_str(), (unsigned long)i.bytes, (unsigned long)(part ? part->size : 0),
             (unsigned long)(part ? part->address : 0), (unsigned long)i.openUs);
  out.printf("  searches read the keys from %s\n", keysCopy ? "PSRAM" : "flash");
  out.printf("  CRC32 check: %s", crcText(i.crcOk));
  if (i.crcOk >= 0) out.printf(" (%lu ms)", (unsigned long)i.crcMs);
  out.println();
}

bool parseCrc(const string &s, uint32_t *crc) {
  if (s.size() != 8) return false;
  char *end = nullptr;
  const unsigned long v = strtoul(s.c_str(), &end, 16);
  if (!end || *end) return false;
  *crc = (uint32_t)v;
  return true;
}

struct Check {
  Out &out;
  int pass = 0, fail = 0;
  void operator()(bool ok, const string &what) {
    out.printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
    (ok ? pass : fail)++;
  }
};

bool hasId(const std::vector<Title> &v, const char *id) {
  for (const Title &t : v)
    if (t.id == id) return true;
  return false;
}

void selftest(Out &out) {
  Check c{out};
  const struct {
    uint32_t crc;
    int disk;
  } dp[] = {{0x62746b9f, 1}, {0xc826cbe4, 2}, {0x74bced4d, 3}, {0x3cb7b52f, 4}};
  for (auto &x : dp) {
    auto m = lookup(x.crc);
    char what[96];
    snprintf(what, sizeof what, "lookup %08lx -> Deluxe Paint V v5.2, disk %d of 4", (unsigned long)x.crc, x.disk);
    c(m.size() == 1 && m[0].title.name == "Deluxe Paint V v5.2" && m[0].disk == x.disk && m[0].of == 4, what);
  }
  Full w;
  c(entry("130819", &w) && w.title.name == "Worms" && w.title.year == 1995 && w.title.publisher == "Ocean Software" &&
        w.disks.size() == 5,
    "ID 130819 -> Worms, 1995, Ocean Software, 5 disk entries");
  auto sh = search("space harrier", 50);
  bool plain = false, ret = false;
  for (const Title &t : sh) {
    plain |= t.name == "Space Harrier";
    ret |= t.name == "Space Harrier: Return to the Fantasy Zone";
  }
  c(plain && ret, "search \"space harrier\" -> Space Harrier and ... Return to the Fantasy Zone");
  c(lookup(0x000ec473).size() > 1, "pack CRC 000ec473 -> more than one title");
  auto sv = search("svar pa tal", 10);
  c(!sv.empty() && sv[0].id == "424712", "search \"svar pa tal\" -> Svar Pa Tal (424712)");
  c(hasId(search("harald hardtand", 10), "144292"), "search \"harald hardtand\" finds the name with an a-ring");
  c(hasId(search("amiwale", 10), "209526"), "search \"amiwale\" finds the name with an e-acute");
  c(hasId(search("bord", 50), "422489"), "search \"bord\" finds the name with an o-umlaut");
  Title t;
  c(title("1941", &t) && t.name == "1941", "ID \"1941\" (an all-digit slug) found as text");
  c(lookup(0x12345678).empty(), "an unknown CRC -> nothing");
  out.printf("selftest: %d/%d PASS%s\n", c.pass, c.pass + c.fail, c.fail ? " (some FAILED)" : "");
}

const char *const BENCH_QUERIES[] = {"the", "spa", "lem", "zzz", "ing"};

void bench(Out &out) {
  // 1000 lookups of the CRCs of random disks, each a full call (map, look up, copy, unmap).
  std::vector<uint32_t> crcs;
  {
    View v;
    if (!v.ok) return;
    while (crcs.size() < 1000) {
      amigadb::Disk d;
      if (v.db.disks((uint16_t)(esp_random() % v.db.count()), &d, 1)) crcs.push_back(d.crc);
    }
  }
  uint64_t sum = 0;
  uint32_t worst = 0, us = 0;
  for (uint32_t crc : crcs) {
    if (lookup(crc, 16, &us).empty()) out.printf("  ! lookup %08lx found nothing\n", (unsigned long)crc);
    sum += us;
    worst = std::max(worst, us);
  }
  out.printf("lookup: 1000 CRCs, worst %.2f ms, mean %.3f ms (target < 5 ms)\n", worst / 1000.0, sum / 1000.0 / 1000.0);
}

// The 3-letter searches, 3 times each; returns the worst (us).
uint32_t benchSearches(Out &out, const char *where) {
  uint32_t sworst = 0, us = 0;
  for (const char *q : BENCH_QUERIES) {
    uint32_t w = 0, total = 0;
    size_t n = 0;
    for (int k = 0; k < 3; k++) {
      n = search(q, 50, &us).size();
      total += us;
      w = std::max(w, us);
    }
    sworst = std::max(sworst, w);
    out.printf("search \"%s\" (%s): %u results, worst %.1f ms, mean %.1f ms\n", q, where, (unsigned)n, w / 1000.0,
               total / 3000.0);
  }
  out.printf("search worst (%s) %.1f ms (target < 100 ms)\n", where, sworst / 1000.0);
  return sworst;
}

void benchAll(Out &out) {
  // Timed at the web server's priority, as a search from the web page runs (the console's task
  // is the lowest: everything else would be counted too). From 0.144 a search's pass over the keys
  // lowers itself to the main loop's priority wherever it runs, here too.
  const UBaseType_t prio = uxTaskPriorityGet(nullptr);
  vTaskPrioritySet(nullptr, 5);
  out.println("(timed at the web server's priority, 5)");
  bench(out);
  const bool had = keysCopy != nullptr;
  out.printf("keys pass, no compare: flash %.1f ms\n", rawPassUs(false) / 1000.0);
  benchSearches(out, had ? "keys in PSRAM" : "keys in flash");
  // The other choice, for comparison (ARD_CATALOGUE_KEYS_PSRAM).
  char *tmp = nullptr;
  if (had) {
    char *keep = keysCopy;
    setKeysCopy(nullptr);
    benchSearches(out, "keys in flash");
    setKeysCopy(keep);
  } else if ((tmp = copyKeys()) != nullptr) {
    setKeysCopy(tmp);
    out.printf("keys pass, no compare: PSRAM %.1f ms\n", rawPassUs(true) / 1000.0);
    benchSearches(out, "keys in PSRAM (for comparison)");
    setKeysCopy(nullptr);
    heap_caps_free(tmp);
  }
  vTaskPrioritySet(nullptr, prio);
}

// `catalogue bench psram`: the lookups and searches from a task whose stack is in PSRAM, so every
// map and unmap goes through catmap (the path a PSRAM-stack caller takes). Priority 5, as benchAll.
struct PsramBench {
  Out *out;
  SemaphoreHandle_t done;
};

void psramBenchTask(void *arg) {
  auto *pb = (PsramBench *)arg;
  pb->out->println("(timed from a PSRAM stack, through catmap, at priority 5)");
  bench(*pb->out);
  benchSearches(*pb->out, keysCopy ? "keys in PSRAM" : "keys in flash");
  xSemaphoreGive(pb->done);
  vTaskSuspend(nullptr);  // deleted by the command, which frees the stack
}

void benchPsram(Out &out) {
  PsramBench pb{&out, xSemaphoreCreateBinary()};
  TaskHandle_t t = nullptr;
  if (!pb.done ||
      xTaskCreatePinnedToCoreWithCaps(psramBenchTask, "catbenchp", 4096, &pb, 5, &t, 1,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    out.println("Couldn't start the bench (not enough memory).");
  } else {
    xSemaphoreTake(pb.done, portMAX_DELAY);
    while (eTaskGetState(t) != eSuspended) vTaskDelay(1);
    vTaskDeleteWithCaps(t);
  }
  if (pb.done) vSemaphoreDelete(pb.done);
}

void benchTask(void *arg) {
  const uint32_t seconds = (uint32_t)(uintptr_t)arg;
  const int64_t end = esp_timer_get_time() + (int64_t)seconds * 1000000;
  uint32_t n = 0, worst = 0, us = 0;
  uint64_t sum = 0;
  while (esp_timer_get_time() < end) {
    search(BENCH_QUERIES[n % 5], 50, &us);
    n++;
    sum += us;
    worst = std::max(worst, us);
    taskYIELD();
  }
  CONSOLE.printf("catalogue bench: %lu searches in %lu s, worst %.1f ms, mean %.1f ms\n", (unsigned long)n,
                 (unsigned long)seconds, worst / 1000.0, n ? sum / (double)n / 1000.0 : 0.0);
  benchRunning = false;
  vTaskDelete(nullptr);
}

bool cmdCatalogue(const console::Args &a, Out &out) {
  const string sub = a[1];
  if (sub.empty() || sub == "status") {
    printStatus(out);
    return true;
  }
  if (!present() && sub != "verify") {
    printStatus(out);
    return true;
  }
  if (sub == "search") {
    string text = a.rest.size() > 6 ? a.rest.substr(6) : "";
    size_t limit = 20;
    // A trailing number after other words is the limit ("lemmings 5"); on its own it's the query.
    const size_t sp = text.find_last_of(' ');
    if (sp != string::npos && text.find_first_not_of("0123456789", sp + 1) == string::npos && sp + 1 < text.size()) {
      limit = (size_t)atoi(text.c_str() + sp + 1);
      text.resize(sp);
    }
    if (text.empty()) return false;
    uint32_t us = 0;
    auto v = search(text, limit, &us);
    for (const Title &t : v) printTitle(out, t);
    out.printf("%u found in %.1f ms\n", (unsigned)v.size(), us / 1000.0);
    return true;
  }
  if (sub == "lookup") {
    uint32_t crc;
    if (!parseCrc(a[2], &crc)) return false;
    uint32_t us = 0;
    auto m = lookup(crc, 16, &us);
    for (const Match &x : m)
      out.printf("  %s  disk %u%s%s  (%s)\n", x.title.name.c_str(), x.disk, x.of ? " of " : "",
                 x.of ? std::to_string(x.of).c_str() : "", x.title.id.c_str());
    out.printf("%s in %.2f ms\n", m.empty() ? "not in the catalogue" : (std::to_string(m.size()) + " found").c_str(),
               us / 1000.0);
    return true;
  }
  if (sub == "entry") {
    const string id = a.rest.size() > 5 ? a.rest.substr(5) : "";
    if (id.empty()) return false;
    Full f;
    if (!entry(id, &f)) {
      out.printf("There's no title with the ID '%s' in the catalogue.\n", id.c_str());
      return true;
    }
    const Title &t = f.title;
    out.printf("%s  (ID %s)\n  %s, %s, %s\n", t.name.c_str(), t.id.c_str(), amigadb::typeName(t.type),
               t.year ? std::to_string(t.year).c_str() : "year unknown",
               t.publisher.empty() ? "publisher unknown" : t.publisher.c_str());
    if (!f.url.empty()) out.printf("  link: %s\n", f.url.c_str());
    for (const amigadb::Disk &d : f.disks)
      out.printf("  disk %u%s%s  crc %08lx\n", d.disk, d.of ? " of " : "", d.of ? std::to_string(d.of).c_str() : "",
                 (unsigned long)d.crc);
    for (const amigadb::Image &im : f.images)
      out.printf("  %-10s %-3s %s%s\n", amigadb::imageKindName(im.kind), amigadb::regionCode(im.region),
                 amigadb::IMAGE_BASE_URL, im.file);
    return true;
  }
  if (sub == "verify") {
    uint32_t ms = 0;
    const bool ok = verify(&ms);
    out.printf("catalogue CRC32: %s (%lu ms)\n", ok ? "good" : "BAD or not installed", (unsigned long)ms);
    return true;
  }
  if (sub == "selftest") {
    selftest(out);
    return true;
  }
  if (sub == "bench") {
    if (a.size() > 2 && a[2] == "psram") {
      benchPsram(out);
      return true;
    }
    if (a.size() > 2) {
      const int s = atoi(a[2].c_str());
      if (s <= 0 || s > 3600) return false;
      if (benchRunning.exchange(true)) {
        out.println("A catalogue bench is already running.");
        return true;
      }
      if (xTaskCreatePinnedToCore(benchTask, "catbench", 4096, (void *)(uintptr_t)s, 1, nullptr, 1) != pdPASS) {
        benchRunning = false;
        out.println("Couldn't start the bench (not enough memory).");
        return true;
      }
      out.printf("Searching back to back for %d s in the background; the result goes to the log.\n", s);
      return true;
    }
    benchAll(out);
    return true;
  }
  return false;
}

}  // namespace

// ------------------------------------------------------------------ public

Info info() {
  InfoLock l;
  return inf;
}

bool present() { return on; }

std::vector<Title> search(const string &query, size_t max, uint32_t *us) {
  const int64_t t0 = esp_timer_get_time();
  std::vector<Title> out;
  if (max > MAX_RESULTS) max = MAX_RESULTS;
  {
    View v;
    if (v.ok && max) {
      uint16_t recs[MAX_RESULTS];
      size_t n;
      {
        // The pass over every key (~740 KB, up to ~50 ms of CPU) at the main loop's priority, so a
        // web request's task (priority 4 or 5) doesn't stop the LEDs, button and touch logo meanwhile.
        // Only the pass: at that priority the rest of a request took longer (0.143).
        AtMainLoopPriority low;
        n = v.db.search(query.c_str(), recs, max);
      }
      out.resize(n);
      for (size_t i = 0; i < n; i++) copyTitle(v.db, recs[i], out[i]);
    }
  }
  if (us) *us = since(t0);
  return out;
}

std::vector<Match> lookup(uint32_t crc, size_t max, uint32_t *us) {
  const int64_t t0 = esp_timer_get_time();
  std::vector<Match> out;
  if (max > 32) max = 32;
  {
    View v;
    if (v.ok) {
      amigadb::Hit hits[32];
      const size_t n = v.db.lookupCrc(crc, hits, max);
      out.resize(n);
      for (size_t i = 0; i < n; i++) {
        copyTitle(v.db, hits[i].rec, out[i].title);
        out[i].disk = hits[i].disk;
        out[i].of = hits[i].of;
      }
    }
  }
  if (us) *us = since(t0);
  return out;
}

bool title(const string &id, Title *out) {
  View v;
  uint16_t rec;
  return v.ok && v.db.findId(id.c_str(), rec) && copyTitle(v.db, rec, *out);
}

bool entry(const string &id, Full *out) {
  View v;
  uint16_t rec;
  if (!v.ok || !v.db.findId(id.c_str(), rec) || !copyTitle(v.db, rec, out->title)) return false;
  char buf[512];
  const char *u = v.db.url(rec, buf, sizeof buf);
  out->url = u ? u : "";
  out->disks.resize(255);
  out->disks.resize(v.db.disks(rec, out->disks.data(), out->disks.size()));
  out->images.resize(64);
  out->images.resize(v.db.images(rec, out->images.data(), out->images.size()));
  return true;
}

bool verify(uint32_t *ms) {
  const int64_t t0 = esp_timer_get_time();
  uint32_t size, stored;
  {
    InfoLock l;
    size = inf.bytes;
  }
  if (!part || size < amigadb::HEADER_SIZE) {
    if (ms) *ms = 0;
    return false;
  }
  if (esp_partition_read(part, 12, &stored, 4) != ESP_OK) return false;
  uint32_t crc = 0;
  bool readOk = true;
  for (uint32_t off = 0; off < size && readOk; off += CRC_CHUNK) {
    const uint32_t n = std::min(CRC_CHUNK, size - off);
    {
      Map m(off, n);
      if (!m.ptr()) {
        readOk = false;
        break;
      }
      const uint32_t skip = off == 0 ? amigadb::HEADER_SIZE : 0;
      crc = adffmt::crc32(m.ptr() + skip, n - skip, crc);
    }
    vTaskDelay(1);  // flash writes, and everything else on this core, get in between
  }
  const uint32_t took = since(t0) / 1000;
  if (ms) *ms = took;
  const bool ok = readOk && crc == stored;
  {
    InfoLock l;
    inf.crcOk = ok ? 1 : 0;
    inf.crcMs = took;
  }
  if (ok) {
    CONSOLE.printf("catalogue: CRC32 good (%lu ms)\n", (unsigned long)took);
  } else {
    CONSOLE.printf("  ! catalogue: CRC32 check FAILED (%s): the catalogue is off. Flash it again: idf.py -p COMx "
                   "amigadb-flash\n",
                   readOk ? "the file is damaged" : "the partition couldn't be mapped");
    turnOff("bad CRC");
  }
  return ok;
}

void begin() {
  mapMtx = xSemaphoreCreateMutex();
  infoMtx = xSemaphoreCreateMutex();
  const size_t ramBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  console::add({"catalogue", "[search <text> [limit]|lookup <crc>|entry <id>|verify|selftest|bench [seconds|psram]]",
                "the Amiga software catalogue: status; search titles; find a disk by CRC32; show a title; "
                "check its CRC32; self-test; time lookups and searches (with seconds: searches in the background)",
                "The built-in list of Amiga software, used to recognise disks and suggest titles.", "storage",
                console::SLOW, cmdCatalogue});
  state::provide(
      "catalogue",
      [](JsonObject o) {
        const Info i = info();
        o["present"] = i.present;
        o["version"] = i.version;
        o["records"] = i.records;
        if (i.crcOk < 0) o["crcOk"] = nullptr;
        else o["crcOk"] = i.crcOk == 1;
      },
      1000);

  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, SUBTYPE, "amigadb");
  auto off = [](const char *why) {
    turnOff(why);
    CONSOLE.printf("catalogue: not installed (%s); everything else works. Flash it with: idf.py -p COMx "
                   "amigadb-flash\n",
                   why);
  };
  if (!part) return off("no amigadb partition");
  // The helper first: nothing maps without it. Internal stack (it maps), priority 5 (the web server's,
  // above every caller), core 1. Its stack size is measured with `mem`.
  reqSem = xSemaphoreCreateBinary();
  doneSem = xSemaphoreCreateBinary();
  if (!reqSem || !doneSem ||
      xTaskCreatePinnedToCore(mapTask, "catmap", MAP_STACK, nullptr, 5, &mapHelper, 1) != pdPASS) {
    mapHelper = nullptr;
    return off("its mapping helper couldn't start");
  }
  uint8_t h[amigadb::HEADER_SIZE];
  if (esp_partition_read(part, 0, h, sizeof h) != ESP_OK) return off("the partition can't be read");
  bool erased = true;
  for (uint8_t b : h) erased &= b == 0xFF;
  if (erased) return off("not flashed");
  uint16_t ver;
  memcpy(&ver, h + 4, 2);
  if (memcmp(h, "AMDB", 4) != 0) return off("bad header");
  if (ver != amigadb::VERSION) {
    static char why[40];
    snprintf(why, sizeof why, "unsupported version %u", ver);
    {
      InfoLock l;
      inf.version = ver;
    }
    return off(why);
  }
  memcpy(&fileSize, h + 8, 4);
  if (fileSize < amigadb::HEADER_SIZE || fileSize > part->size) return off("bad header");
  mapLen = std::min<uint32_t>((fileSize + PAGE - 1) & ~(PAGE - 1), part->size);

  on = true;  // View maps only while on
  const int64_t t0 = esp_timer_get_time();
  amigadb::Status st;
  uintptr_t addr = 0;
  Info i;
  {
    View v;
    st = !v.m.ptr() ? amigadb::Status::TooSmall : v.db.open(v.m.ptr(), fileSize);
    addr = (uintptr_t)v.m.ptr();
    if (st == amigadb::Status::Ok) {
      i.records = v.db.count();
      i.disks = v.db.diskCount();
      i.images = v.db.imageCount();
      i.publishers = v.db.publisherCount();
      i.buildDate = v.db.buildDate();
    }
  }
  const uint32_t openUs = since(t0);
  if (!addr) return off("the partition couldn't be mapped");
  if (st != amigadb::Status::Ok) return off(amigadb::statusName(st));
  i.present = true;
  i.version = ver;
  i.bytes = fileSize;
  i.openUs = openUs;
  {
    InfoLock l;
    inf = i;
  }
  webui::setCapability("catalogue", true);
  CONSOLE.printf("catalogue: %lu titles, %lu disks, built %s; mapped %lu KB at 0x%08lx and opened in %lu us\n",
                 (unsigned long)i.records, (unsigned long)i.disks, dateText(i.buildDate).c_str(),
                 (unsigned long)(mapLen / 1024), (unsigned long)addr, (unsigned long)openUs);
#if CONFIG_ARD_CATALOGUE_KEYS_PSRAM
  if (char *c = copyKeys()) {
    setKeysCopy(c);
    CONSOLE.println("catalogue: search keys copied to PSRAM (ARD_CATALOGUE_KEYS_PSRAM)");
  } else {
    CONSOLE.println("  ! catalogue: no room in PSRAM for the search keys: searching flash");
  }
#endif
  // The whole-file CRC check, at low priority on core 1: a bad CRC turns the catalogue off.
  if (xTaskCreatePinnedToCore(crcTask, "catcrc", 4096, nullptr, 1, nullptr, 1) != pdPASS)
    CONSOLE.println("  ! catalogue: the CRC check couldn't start");
  const size_t ramAfter = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  CONSOLE.printf("catalogue: internal RAM %ld bytes used by start-up (incl. the CRC check's 4 KB stack)\n",
                 (long)ramBefore - (long)ramAfter);
}

}  // namespace catalogue
