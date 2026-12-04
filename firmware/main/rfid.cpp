// rfid.cpp - see rfid.h.
#include "rfid.h"

#include <ctype.h>
#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <deque>
#include <map>
#include <mutex>

#include "Rc522.h"
#include "RfidTracker.h"
#include "app.h"
#include "console.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "drive_log.h"
#include "esp_heap_caps.h"
#include "library_store.h"
#include "media.h"
#include "pins.h"
#include "settings_nvs.h"
#include "touch_logo.h"
#include "web_ws.h"
#include "webui.h"

namespace rfid {

namespace {

using std::string;

constexpr uint32_t POLL_MS = 150;
constexpr uint32_t RETRY_MS = 5000;     // init again while the reader doesn't answer
constexpr int FAILS_TO_GIVE_UP = 5;     // failed polls in a row: "not responding"
constexpr uint32_t CHECK_EVERY = 10;    // polls between checks of VersionReg and the settings
constexpr uint32_t TOUCH_MS = 3600000;  // lastSeen saved at most once an hour per tag

// ---- settings (cached: the task and the loop read atomics, never the registry)
std::atomic<bool> enabled{true}, insertOnArrive{true}, ejectOnLeave{true};
std::atomic<uint32_t> removeMs{1500};
std::atomic<int> gainDb{48};

// ---- shared between the task, the loop and the providers
enum class RState : uint8_t { Starting, Ready, NotResponding, Off };
const char *stateName(RState s) {
  switch (s) {
    case RState::Ready: return "ready";
    case RState::NotResponding: return "not_responding";
    case RState::Off: return "off";
    default: return "starting";
  }
}

struct Mapping {
  bool known = false, trashed = false;
  string coll, collName, nickname;
  int disk = 0, of = 0;
};

struct TagEvent {
  rfidtrack::Event::Type type;
  string uid;
  bool sim;
};

std::mutex mtx;
struct Shared {
  RState state = RState::Starting;
  bool found = false;  // a reader answered since power-up
  uint8_t version = 0;
  uint32_t errors = 0, collisions = 0;
  string present;      // the tag on the reader ("" none)
  bool presentSim = false;
  uint16_t atqa = 0;
  uint8_t sak = 0;
  string sim;          // the simulated tag, "" none
  std::deque<TagEvent> events;
  Mapping mapped;      // of `present`, refreshed by the loop task
  string mappedUid;
} sh;

// ---- the loop task's own
string owner, ownerColl;               // the tag that put the collection in the drive, and which
std::map<string, uint32_t> touched;    // uid -> millis() of its last lastSeen write
uint32_t mappedRev = 0;
bool lastFound = false;

string S(const library::Str &s) { return string(s.data(), s.size()); }

Mapping lookup(const string &uid) {
  Mapping m;
  if (uid.empty()) return m;
  libstore::read([&](const library::Library &lib) {
    const library::Tag *t = lib.tag(uid);
    if (!t) return;
    m.known = true;
    m.coll = S(t->coll);
    m.disk = t->disk;
    m.nickname = S(t->nickname);
    if (const library::Collection *c = lib.collection(t->coll)) {
      m.collName = S(c->name);
      m.of = (int)c->disks.size();
      m.trashed = !c->trashed.empty();
    }
  });
  return m;
}

// "Lemmings (disk 1)", or "Lemmings" for a one-disk collection.
string what(const Mapping &m) {
  return m.of > 1 ? m.collName + " (disk " + std::to_string(m.disk) + ")" : m.collName;
}

// ------------------------------------------------------------------ the reader (SPI3)
struct Bus : rc522::SpiBus {
  spi_device_handle_t dev = nullptr;
  void transfer(const uint8_t *tx, uint8_t *rx, size_t n) override {
    spi_transaction_t t = {};
    t.length = n * 8;
    if (n <= 4) {
      t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
      memcpy(t.tx_data, tx, n);
    } else {
      t.tx_buffer = tx;
      t.rx_buffer = rx;
    }
    if (spi_device_polling_transmit(dev, &t) != ESP_OK) {
      memset(rx, 0, n);
      return;
    }
    if (n <= 4) memcpy(rx, t.rx_data, n);
  }
};
struct Rst : rc522::ResetPin {
  void set(bool high) override { gpio_set_level(pins::RFID_RST, high ? 1 : 0); }
};
struct Clk : rc522::Clock {
  uint32_t ms() override { return millis(); }
  void delayMs(uint32_t ms) override { delay(ms ? ms : 1); }
};

Bus bus;
Rst rst;
Clk clk;
rc522::Reader reader(bus, &rst, clk);

bool startBus() {
  gpio_set_level(pins::RFID_RST, 0);  // still powered down until init()
  gpio_config_t irq = {};
  irq.pin_bit_mask = 1ULL << pins::RFID_IRQ;
  irq.mode = GPIO_MODE_INPUT;  // reserved for a low-power mode; polling needs no interrupt
  irq.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&irq);
  spi_bus_config_t b = {};
  b.mosi_io_num = pins::RFID_MOSI;
  b.miso_io_num = pins::RFID_MISO;
  b.sclk_io_num = pins::RFID_SCK;
  b.quadwp_io_num = -1;
  b.quadhd_io_num = -1;
  esp_err_t e = spi_bus_initialize(SPI3_HOST, &b, SPI_DMA_DISABLED);
  if (e != ESP_OK) {
    CONSOLE.printf("  ! rfid: SPI3 bus: %s\n", esp_err_to_name(e));
    return false;
  }
  spi_device_interface_config_t d = {};
  d.mode = 0;
  d.clock_speed_hz = 4 * 1000 * 1000;  // plenty for UIDs; the MFRC522 allows 10 MHz
  d.spics_io_num = pins::RFID_SS;
  d.queue_size = 1;
  e = spi_bus_add_device(SPI3_HOST, &d, &bus.dev);
  if (e != ESP_OK) {
    CONSOLE.printf("  ! rfid: SPI3 device: %s\n", esp_err_to_name(e));
    return false;
  }
  return true;
}

void setState(RState s, uint8_t version = 0) {
  std::lock_guard<std::mutex> l(mtx);
  sh.state = s;
  if (s == RState::Ready) {
    sh.found = true;
    sh.version = version;
  }
}

// The tracker's events, and the tag on the reader, for the loop task and the providers.
void publish(const std::vector<rfidtrack::Event> &ev, const rfidtrack::Tracker &tr, bool sim, const rc522::Uid *read) {
  std::lock_guard<std::mutex> l(mtx);
  for (const rfidtrack::Event &e : ev) {
    if (sh.events.size() >= 16) sh.events.pop_front();
    sh.events.push_back({e.type, e.uid, sim});
  }
  if (sh.present != tr.present()) {
    sh.present = tr.present();
    sh.presentSim = sim;
    sh.atqa = 0;
    sh.sak = 0;
  }
  if (read && read->hex() == sh.present) {
    sh.atqa = read->atqa;
    sh.sak = read->sak;
  }
}

void task(void *) {
  rfidtrack::Tracker tr(removeMs.load());
  const bool busOk = startBus();
  RState st = RState::Starting;
  uint32_t lastTry = 0, polls = 0;
  int fails = 0, gainApplied = -1;
  bool tried = false, simTag = false;
  TickType_t wake = xTaskGetTickCount();
  std::vector<rfidtrack::Event> ev;
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(POLL_MS));
    const uint32_t now = millis();
    ev.clear();
    tr.setRemoveMs(removeMs.load());
    if (!enabled.load() || !busOk) {
      if (st != RState::Off) {
        if (st == RState::Ready) reader.antenna(false);
        reader.powerDown();
        st = RState::Off;
        setState(st);
        tr.forget();  // turned off isn't the tag leaving: the disk stays in
        simTag = false;
        publish(ev, tr, false, nullptr);
        if (!busOk) CONSOLE.println("  ! rfid: the reader's SPI bus couldn't start");
      }
      tried = false;
      continue;
    }
    // (Re)start the reader: at once, then every 5 s while it doesn't answer.
    if (st != RState::Ready && (!tried || now - lastTry >= RETRY_MS)) {
      tried = true;
      lastTry = now;
      gainApplied = gainDb.load();
      const uint8_t v = reader.init(rc522::gainReg(gainApplied));
      if (rc522::versionOk(v)) {
        CONSOLE.printf("rfid: reader ready: %s (VersionReg 0x%02X)\n", rc522::chipName(v), v);
        st = RState::Ready;
        fails = 0;
        setState(st, v);
      } else if (st != RState::NotResponding) {
        CONSOLE.printf("rfid: no reader answers (VersionReg 0x%02X): check its wiring and 3.3 V supply. "
                       "Trying again every 5 s.\n", v);
        st = RState::NotResponding;
        setState(st);
      }
    }
    if (st == RState::Ready && gainDb.load() != gainApplied) {
      gainApplied = gainDb.load();
      reader.setGain(rc522::gainReg(gainApplied));
    }

    string sim;
    {
      std::lock_guard<std::mutex> l(mtx);
      sim = sh.sim;
    }
    rc522::Uid got;
    bool haveRead = false;
    if (!sim.empty()) {
      simTag = true;
      tr.update(now, sim, ev);
    } else if (st == RState::Ready) {
      const rc522::ReadResult r = reader.readUid();
      bool failed = false;
      switch (r.status) {
        case rc522::Status::Ok:
          got = r.uid;
          haveRead = true;
          tr.update(now, got.hex(), ev);
          break;
        case rc522::Status::NoCard: tr.update(now, "", ev); break;
        case rc522::Status::Collision: {
          std::lock_guard<std::mutex> l(mtx);
          sh.collisions++;
        }
          tr.unsure(now);
          break;
        default: {
          std::lock_guard<std::mutex> l(mtx);
          sh.errors++;
        }
          // A command that never finished (MISO stuck low), or garbage with no chip behind it
          // (MISO floating high reads as every error at once): either way VersionReg says.
          failed = r.fault == rc522::Fault::Timeout || !rc522::versionOk(reader.version());
          tr.unsure(now);
          break;
      }
      if (++polls % CHECK_EVERY == 0) {
        if (!rc522::versionOk(reader.version())) {
          failed = true;
        } else if (!reader.configured()) {
          CONSOLE.println("rfid: the reader lost its settings (a power glitch?): setting it up again");
          reader.init(rc522::gainReg(gainApplied));
        }
      }
      fails = failed ? fails + 1 : 0;
      if (fails >= FAILS_TO_GIVE_UP) {
        CONSOLE.println("rfid: the reader stopped answering. Trying again every 5 s.");
        st = RState::NotResponding;
        lastTry = now;
        setState(st);
        tr.forget();  // the disk stays in: a lost reader isn't the tag being taken away
      }
      simTag = false;
    } else if (simTag) {
      tr.update(now, "", ev);  // the simulated tag went, with no reader to read anything else
      if (tr.present().empty()) simTag = false;
    }
    publish(ev, tr, !sim.empty() || simTag, haveRead ? &got : nullptr);
  }
}

// ------------------------------------------------------------------ the loop task
void touch(const Mapping &m, const string &uid) {
  if (!m.known) return;
  const uint32_t now = millis();
  auto it = touched.find(uid);
  if (it != touched.end() && now - it->second < TOUCH_MS) return;
  touched[uid] = now;
  libstore::touchTag(uid);
}

void message(const char *event, const string &uid, const Mapping *m) {
  JsonDoc d;
  d["t"] = "rfid";
  d["event"] = event;
  d["uid"] = uid;
  if (m && m->known) {
    d["coll"] = m->coll;
    d["collName"] = m->collName;
    d["disk"] = m->disk;
  }
  if (m && !m->known && !strcmp(event, "arrived")) d["unknown"] = uid;
  string s;
  serializeJson(d, s);
  webws::broadcast("rfid", s);
}

void arrived(const string &uid, bool sim) {
  eventlog::post(evlog::Type::TagIn, (int32_t)(uid.size() / 2), sim ? 1 : 0, 0, 0, 0, nullptr, uid.c_str());
  const Mapping m = lookup(uid);
  message("arrived", uid, &m);
  if (!m.known) {
    CONSOLE.printf("rfid: tag %s isn't linked to a collection (link it on the RFID Tags page, or rfid assign)\n",
                   uid.c_str());
    return;
  }
  touch(m, uid);
  if (m.collName.empty() || m.trashed) {
    webws::toast("error", "This tag is linked to " + (m.collName.empty() ? string("a collection that's gone") : m.collName) +
                              (m.trashed ? ", which is in the Trashcan. Put it back to use the tag." : ". Link it again."));
    return;
  }
  const media::Status s = media::status();
  if (s.setId == m.coll && (s.disk + 1 == m.disk || s.pendingDisk + 1 == m.disk)) {
    owner = uid;  // already in: taking the tag away ejects it all the same
    ownerColl = m.coll;
    return;
  }
  if (!insertOnArrive.load()) {
    webws::toast("info", "The tag for " + what(m) + " is on the drive. (RFID settings: it doesn't put disks in.)");
    return;
  }
  string err;
  if (!libstore::insertCollection(m.coll, m.disk, &err)) {
    webws::toast("error", "The tag for " + what(m) + " is on the drive, but it can't go in: " + err);
    CONSOLE.printf("rfid: tag %s: %s\n", uid.c_str(), err.c_str());
    return;
  }
  owner = uid;
  ownerColl = m.coll;
  CONSOLE.printf("rfid: tag %s puts %s in the drive\n", uid.c_str(), what(m).c_str());
  webws::toast("info", what(m) + " inserted from its tag.");
}

void left(const string &uid, bool sim) {
  eventlog::post(evlog::Type::TagOut, (int32_t)(uid.size() / 2), sim ? 1 : 0, 0, 0, 0, nullptr, uid.c_str());
  message("left", uid, nullptr);
  if (owner != uid) return;
  owner.clear();
  const string coll = ownerColl;
  ownerColl.clear();
  if (!ejectOnLeave.load()) return;
  const media::Status s = media::status();
  if (s.setId != coll || (!s.present && !s.loading && s.pendingDisk < 0)) return;
  CONSOLE.printf("rfid: tag %s left: ejecting %s\n", uid.c_str(), s.setName.c_str());
  media::remove();
  webws::toast("info", s.setName + " ejected: its tag left the drive.");
}

// ------------------------------------------------------------------ console
void printStatus(console::Out &out) {
  JsonDoc d;
  state(d.to<JsonObject>());
  JsonObjectConst r = d["reader"];
  if (!d["enabled"].as<bool>()) out.println("rfid: turned off (set rfid.enabled on)");
  else if (r["ok"].as<bool>())
    out.printf("rfid: reader %s (VersionReg %s), ready; %lu errors, %lu collisions\n", r["chip"].as<const char *>(),
               r["version"].as<const char *>(), (unsigned long)r["errors"].as<uint32_t>(),
               (unsigned long)r["collisions"].as<uint32_t>());
  else out.printf("rfid: %s\n", r["found"].as<bool>() ? "the reader stopped answering" : "no reader found");
  JsonObjectConst p = d["present"];
  if (p.isNull()) {
    out.println("rfid: no tag on the reader");
  } else {
    out.printf("rfid: tag %s (%s, %u bytes) on the reader: ", p["uid"].as<const char *>(), p["kind"].as<const char *>(),
               p["bytes"].as<unsigned>());
    JsonObjectConst m = p["mapped"];
    if (m.isNull()) out.println("not linked");
    else out.printf("%s, disk %d\n", m["collName"].as<const char *>(), m["disk"].as<int>());
  }
  out.printf("rfid: on arrival %s, on leaving %s, removed after %lu ms, gain %d dB\n",
             insertOnArrive ? "insert" : "nothing", ejectOnLeave ? "eject" : "keep", (unsigned long)removeMs.load(),
             gainDb.load());
}

void printTags(console::Out &out) {
  struct Row {
    string uid, coll, nick, seen;
    int disk;
  };
  std::vector<Row> rows;
  libstore::read([&](const library::Library &lib) {
    for (const library::Tag *t : lib.tags()) {
      const library::Collection *c = lib.collection(t->coll);
      rows.push_back({S(t->uid), c ? S(c->name) + (c->trashed.empty() ? "" : " (in the Trashcan)") : S(t->coll),
                      S(t->nickname), S(t->lastSeen), t->disk});
    }
  });
  if (rows.empty()) out.println("rfid: no tags linked yet");
  for (const Row &r : rows)
    out.printf("  %-20s %s, disk %d%s%s%s\n", r.uid.c_str(), r.coll.c_str(), r.disk, r.nick.empty() ? "" : "  \"",
               r.nick.c_str(), r.nick.empty() ? "" : "\"");
  for (const Row &r : rows)
    if (!r.seen.empty()) out.printf("  %s last seen %s\n", r.uid.c_str(), r.seen.c_str());
}

// Cuts to at most n characters (UTF-8).
string cutChars(const string &s, size_t n) {
  size_t chars = 0;
  for (size_t i = 0; i < s.size(); i++) {
    if (((unsigned char)s[i] & 0xC0) != 0x80 && chars++ == n) return s.substr(0, i);
  }
  return s;
}

bool cmdRfid(const console::Args &a, console::Out &out) {
  const string sub = a[1];
  if (sub.empty() || sub == "status") {
    printStatus(out);
    return true;
  }
  if (sub == "tags") {
    printTags(out);
    return true;
  }
  if (sub == "sim") {
    if (a.size() < 3) return false;
    string err;
    const string uid = a[2] == "off" ? "" : a[2];
    if (!simulate(uid, &err)) out.printf("rfid: %s\n", err.c_str());
    else out.printf(uid.empty() ? "rfid: simulated tag gone\n" : "rfid: simulated tag %s on the reader\n", normaliseUid(uid).c_str());
    return true;
  }
  if (sub == "forget") {
    const string uid = normaliseUid(a[2]);
    if (uid.empty()) return false;
    const library::Result r = libstore::purge(library::Kind::Tag, uid);
    out.printf("rfid: %s\n", r.ok() ? ("tag " + uid + " forgotten").c_str() : r.message.c_str());
    return true;
  }
  if (sub == "assign") {
    // rfid assign <uid> <collection> [disk]: the collection's name may have spaces.
    const string uid = normaliseUid(a[2]);
    if (uid.empty() || a.size() < 4) return false;
    std::vector<string> words(a.v.begin() + 3, a.v.end());
    int disk = 0;
    string name;
    auto join = [&](size_t n) {
      string s;
      for (size_t i = 0; i < n; i++) s += (i ? " " : "") + words[i];
      return s;
    };
    string id;
    auto find = [&](const string &n) {
      string found;
      libstore::read([&](const library::Library &lib) {
        const library::Collection *c = lib.collectionByName(n);
        if (!c) c = lib.collection(n);
        if (c && c->trashed.empty()) found = S(c->id);
      });
      return found;
    };
    id = find(join(words.size()));
    if (id.empty() && words.size() > 1) {
      char *end;
      const long n = strtol(words.back().c_str(), &end, 10);
      if (*end == 0 && n > 0) {
        id = find(join(words.size() - 1));
        disk = (int)n;
      }
    }
    if (id.empty()) {
      out.printf("rfid: there's no collection called %s\n", join(words.size()).c_str());
      return true;
    }
    library::Tag t;
    string collName;
    int of = 0;
    libstore::read([&](const library::Library &lib) {
      if (const library::Tag *old = lib.tag(uid)) t = library::Tag(*old);
      if (const library::Collection *c = lib.collection(id)) {
        collName = S(c->name);
        of = (int)c->disks.size();
      }
    });
    t.uid = uid;
    t.coll = id;
    t.disk = disk ? disk : 1;
    if (t.nickname.empty()) t.nickname = cutChars(of > 1 ? collName + " disk " + std::to_string(t.disk) : collName, 40).c_str();
    const library::Result r = libstore::putTag(t);
    if (r.ok()) out.printf("rfid: tag %s now puts in %s, disk %d\n", uid.c_str(), collName.c_str(), t.disk);
    else out.printf("rfid: %s\n", r.message.c_str());
    return true;
  }
  return false;
}

// ------------------------------------------------------------------ settings
void addSettings() {
  settings::Registry &r = settings::registry();
  r.addGroup({"rfid", "RFID tags", "What the tags in printed floppies do when you put them on the drive.", "tag", 35});
  settings::Def d;
  d.key = "rfid.enabled";
  d.label = "Read tags";
  d.tip = "Read the tags in printed floppies.";
  d.type = settings::Type::Bool;
  d.def = "on";
  d.order = 1;
  r.add(d);
  d = {};
  d.key = "rfid.onArrive";
  d.label = "When a tag arrives";
  d.tip = "What happens when you put a floppy with a known tag on the drive.";
  d.type = settings::Type::Enum;
  d.def = "insert";
  d.options = {{"insert", "Insert its disk", "Its collection goes into the drive, at the disk the tag is linked to."},
               {"nothing", "Nothing", "The drive only shows which tag it is."}};
  d.order = 2;
  r.add(d);
  d = {};
  d.key = "rfid.onLeave";
  d.label = "When it leaves";
  d.tip = "What happens when you take the floppy away.";
  d.type = settings::Type::Enum;
  d.def = "eject";
  d.options = {{"eject", "Eject", "The disk its tag put in comes out. Disks put in another way stay."},
               {"keep", "Keep the disk in", "The disk stays in the drive."}};
  d.order = 3;
  r.add(d);
  d = {};
  d.key = "rfid.removeMs";
  d.label = "Removal delay";
  d.tip = "How long a tag must be gone before it counts as removed.";
  d.type = settings::Type::Int;
  d.def = "1500";
  d.min = 500;
  d.max = 5000;
  d.step = 100;
  d.unit = "ms";
  d.advanced = true;
  d.order = 4;
  r.add(d);
  d = {};
  d.key = "rfid.gain";
  d.label = "Reader sensitivity";
  d.tip = "Reader sensitivity. Lower it if tags are read from too far away.";
  d.type = settings::Type::Enum;
  d.def = "48";
  d.options = {{"18", "18 dB (least)", ""}, {"23", "23 dB", ""}, {"33", "33 dB", ""},
               {"38", "38 dB", ""},         {"43", "43 dB", ""}, {"48", "48 dB (most)", ""}};
  d.advanced = true;
  d.order = 5;
  r.add(d);
  r.onChange("rfid", [](const settings::Def &d, const string &v) {
    if (d.key == "rfid.enabled") enabled = v == "on";
    else if (d.key == "rfid.onArrive") insertOnArrive = v == "insert";
    else if (d.key == "rfid.onLeave") ejectOnLeave = v == "eject";
    else if (d.key == "rfid.removeMs") removeMs = (uint32_t)atoi(v.c_str());
    else if (d.key == "rfid.gain") gainDb = atoi(v.c_str());
  }, true);
}

}  // namespace

// ------------------------------------------------------------------ public
string normaliseUid(const string &text) {
  string h;
  for (char c : text) {
    if (isxdigit((unsigned char)c)) h += (char)toupper((unsigned char)c);
    else if (c != ':' && c != ' ' && c != '-') return "";
  }
  return h.size() == 8 || h.size() == 14 || h.size() == 20 ? h : "";
}

bool simulate(const string &uid, string *err) {
  string u;
  if (!uid.empty()) {
    u = normaliseUid(uid);
    if (u.empty()) {
      *err = "A tag's ID is 4, 7 or 10 bytes: 8, 14 or 20 hex digits.";
      return false;
    }
  }
  if (!enabled.load()) {
    *err = "RFID is turned off (Settings, RFID tags).";
    return false;
  }
  std::lock_guard<std::mutex> l(mtx);
  sh.sim = u;
  return true;
}

void state(JsonObject o) {
  std::lock_guard<std::mutex> l(mtx);
  o["enabled"] = enabled.load();
  JsonObject r = o["reader"].to<JsonObject>();
  r["found"] = sh.found;
  r["ok"] = sh.state == RState::Ready;
  r["state"] = stateName(sh.state);
  char v[8];
  snprintf(v, sizeof v, "0x%02X", sh.version);
  r["version"] = sh.found ? v : "";
  r["chip"] = sh.found ? rc522::chipName(sh.version) : "";
  r["errors"] = sh.errors;
  r["collisions"] = sh.collisions;
  o["sim"] = !sh.sim.empty();
  if (sh.present.empty()) {
    o["present"] = nullptr;
    return;
  }
  JsonObject p = o["present"].to<JsonObject>();
  p["uid"] = sh.present;
  p["bytes"] = (int)(sh.present.size() / 2);
  p["atqa"] = sh.atqa;
  p["sak"] = sh.sak;
  p["sim"] = sh.presentSim;
  p["kind"] = sh.presentSim ? "simulated tag" : rc522::tagKind(sh.sak, (uint8_t)(sh.present.size() / 2));
  if (sh.mappedUid != sh.present || !sh.mapped.known) {
    p["mapped"] = nullptr;
    return;
  }
  JsonObject m = p["mapped"].to<JsonObject>();
  m["coll"] = sh.mapped.coll;
  m["collName"] = sh.mapped.collName;
  m["disk"] = sh.mapped.disk;
  m["of"] = sh.mapped.of;
  m["nickname"] = sh.mapped.nickname;
  m["trashed"] = sh.mapped.trashed;
}

void service() {
  std::deque<TagEvent> ev;
  string present, mappedUid;
  bool found;
  {
    std::lock_guard<std::mutex> l(mtx);
    ev.swap(sh.events);
    present = sh.present;
    mappedUid = sh.mappedUid;
    found = sh.found && sh.state == RState::Ready;
  }
  if (found != lastFound) {
    lastFound = found;
    webui::setCapability("rfid", found);
  }
  for (const TagEvent &e : ev) {
    touchlogo::lockout(e.type == rfidtrack::Event::Arrived);  // the user's hand is at the slot
    if (e.type == rfidtrack::Event::Arrived) arrived(e.uid, e.sim);
    else left(e.uid, e.sim);
  }
  const uint32_t rev = libstore::rev();
  if (present != mappedUid || rev != mappedRev || !ev.empty()) {
    mappedRev = rev;
    const Mapping m = lookup(present);
    std::lock_guard<std::mutex> l(mtx);
    sh.mapped = m;
    sh.mappedUid = present;
  }
}

void begin() {
  addSettings();
  pins::claimRfid();
  console::add({"rfid", "[tags|assign <uid> <collection> [disk]|forget <uid>|sim <uid>|off]",
                "RFID reader status; linked tags; link or forget a tag; simulate one",
                "Show the tag reader's state and the tag on it.", "rfid", console::WEB | console::SLOW, cmdRfid});
  // Its stack is in PSRAM: the reader's SPI runs without DMA, so nothing on the stack needs internal RAM.
  if (xTaskCreatePinnedToCoreWithCaps(task, "rfid", 4096, nullptr, 2, nullptr, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) !=
      pdPASS)
    CONSOLE.println("  ! rfid: no memory for its task; tags won't be read");
}

}  // namespace rfid
