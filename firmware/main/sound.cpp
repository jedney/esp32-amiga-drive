// sound.cpp - see sound.h.
//
// Timing: every event carries the esp_timer time it happened. The task maps that time to a
// sample position of the synthesiser a fixed ~50 ms later (the DMA queue plus LEAD_US), so the
// steps of a seek keep their exact spacing and separate seeks keep theirs, instead of bunching
// at buffer boundaries. The mapping is re-measured after each block (smoothed); an event that
// would land in the past plays at once.
#include "sound.h"

#include <stdlib.h>

#include <atomic>
#include <new>

#include "DriveSynth.h"
#include "app.h"
#include "audio_out.h"
#include "console.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "settings_nvs.h"

namespace sound {

namespace {

using dsynth::RATE;
using dsynth::Spin;

const char *TAG = "sound";

enum class Kind : uint8_t { Wake, Seek, Eject, Insert, TestSpin };
struct Msg {
  Kind kind = Kind::Wake;
  int16_t from = 0, to = 0;
  uint32_t stepUs = 0;
  int64_t us = 0;  // esp_timer time it happened
};

constexpr int QUEUE_LEN = 64;
constexpr int64_t LEAD_US = 15000;        // margin on top of the DMA queue: events land in the future
constexpr int64_t SLEEP_AFTER_US = 2000000;  // the amplifier sleeps after 2 s with nothing to play
constexpr int64_t TEST_SPIN_US = 3000000;
constexpr uint32_t TEST_STEP_US = 3000;   // FloppyBridge's step rate

QueueHandle_t queue;
dsynth::Synth *synth;
bool hwOk = false;

// Settings, cached for the task and the hooks.
std::atomic<int> volume{60}, spinVol{50};
std::atomic<bool> mute{false}, spinOn{true}, spinAlways{false}, stepOn{true}, insertOn{true}, ejectOn{true};
// The drive, from the hooks: the spin follows these, so a dropped queue entry can't leave it stuck.
std::atomic<bool> diskIn{false};
std::atomic<uint32_t> motorMask{0};
// What the task reports.
std::atomic<uint32_t> nSteps{0}, nInserts{0}, nEjects{0}, nDropped{0}, lastEjectMs{0}, lastInsertMs{0};
std::atomic<uint8_t> spinNow{0};
std::atomic<bool> ampOn{false};

// Task-only state.
int64_t testSpinUntil = 0;
// The synthesiser's cost, for `sound`: time spent rendering against time played, and the worst block.
std::atomic<uint32_t> renderUsMax{0};
uint64_t renderUsTotal = 0, renderFrames = 0;
std::atomic<uint32_t> loadPermille{0};
double offset = 0;  // sample = us * RATE / 1e6 + offset
EXT_RAM_BSS_ATTR int16_t buf[audioout::DMA_FRAMES];

// Never waits from a hook. A lost sound is counted; a lost wake-up isn't (the task looks again
// within 100 ms).
void post(const Msg &m, TickType_t wait = 0) {
  if ((!queue || xQueueSend(queue, &m, wait) != pdTRUE) && m.kind != Kind::Wake)
    nDropped.fetch_add(1, std::memory_order_relaxed);
}

bool audible() { return hwOk && !mute && volume > 0; }

Spin spinTarget(int64_t now) {
  if (now < testSpinUntil) return Spin::Running;
  if (!spinOn || !diskIn) return Spin::Off;
  if (motorMask.load()) return Spin::Running;
  return spinAlways ? Spin::Idle : Spin::Off;
}

dsynth::Gains gains() {
  const float v = volume / 100.0f, s = spinVol / 50.0f;  // perceptual: gain = (v/100)^2; spin 50 % = as designed
  dsynth::Gains g;
  g.master = v * v;
  g.spin = spinOn ? s * s : 0;
  g.step = stepOn ? 1 : 0;
  g.insert = insertOn ? 1 : 0;
  g.eject = ejectOn ? 1 : 0;
  return g;
}

void anchor(bool reset) {
  const double measured = (double)synth->now() - (double)(esp_timer_get_time() - LEAD_US) * (RATE / 1e6);
  offset = reset ? measured : offset + (measured - offset) / 16;
}

uint64_t sampleFor(int64_t us) {
  const double s = (double)us * (RATE / 1e6) + offset;
  const uint64_t now = synth->now();
  return s <= (double)now ? now : (uint64_t)s;
}

void ampOnNow() {
  if (audioout::running()) return;
  if (!audioout::start()) return;
  ampOn = true;
  anchor(true);
}

void ampOffNow(bool fade) {
  if (!audioout::running()) return;
  if (fade) {  // ~23 ms down to silence: no click when muted mid-sound
    constexpr int BLOCKS = 4;
    constexpr size_t N = audioout::DMA_FRAMES;
    for (int k = 0; k < BLOCKS; k++) {
      synth->render(buf, N);
      for (size_t i = 0; i < N; i++) buf[i] = (int16_t)(buf[i] * (1.0f - (float)(k * N + i) / (BLOCKS * N)));
      audioout::write(buf, N);
    }
  }
  audioout::stop();
  synth->silence();
  ampOn = false;
}

uint32_t msAfter(int64_t us, uint64_t want, uint64_t at) {
  return (uint32_t)((us + (int64_t)((at - want) * 1000000ull / RATE)) / 1000);
}

void handle(const Msg &m, bool play) {
  switch (m.kind) {
    case Kind::Seek:
      nSteps.fetch_add((uint32_t)abs(m.to - m.from), std::memory_order_relaxed);
      if (play && stepOn) {
        ampOnNow();
        if (!synth->seek(sampleFor(m.us), m.from, m.to, m.stepUs)) nDropped.fetch_add(1, std::memory_order_relaxed);
      }
      break;
    case Kind::Eject:
      nEjects.fetch_add(1, std::memory_order_relaxed);
      if (play && ejectOn) {
        ampOnNow();
        const uint64_t want = sampleFor(m.us);
        lastEjectMs = msAfter(m.us, want, synth->eject(want));
      } else {
        lastEjectMs = (uint32_t)(m.us / 1000);
      }
      break;
    case Kind::Insert:
      nInserts.fetch_add(1, std::memory_order_relaxed);
      if (play && insertOn) {
        ampOnNow();
        const uint64_t want = sampleFor(m.us);
        lastInsertMs = msAfter(m.us, want, synth->insert(want));  // waits for the eject to finish
      } else {
        lastInsertMs = (uint32_t)(m.us / 1000);
      }
      break;
    case Kind::TestSpin:
      testSpinUntil = m.us + TEST_SPIN_US;
      break;
    case Kind::Wake:
      break;
  }
}

void task(void *) {
  int64_t lastBusy = 0;
  for (;;) {
    const bool play = audible();
    // While the amplifier plays, the I2S write paces this loop; asleep, wait for an event (or
    // look again every 100 ms: a motor or disk change whose wake-up was dropped).
    TickType_t wait = audioout::running() ? 0 : pdMS_TO_TICKS(100);
    Msg m;
    while (xQueueReceive(queue, &m, wait) == pdTRUE) {
      handle(m, play);
      wait = 0;
    }
    const int64_t now = esp_timer_get_time();
    const Spin target = spinTarget(now);
    spinNow = (uint8_t)target;
    if (!play) {
      ampOffNow(true);  // muted, volume 0 or no hardware: the amplifier sleeps at once
      continue;
    }
    synth->setGains(gains());
    synth->setSpin(target);
    if (!synth->idle()) {
      lastBusy = now;
      ampOnNow();
    }
    if (!audioout::running()) continue;
    if (synth->idle() && now - lastBusy > SLEEP_AFTER_US) {
      ampOffNow(false);
      continue;
    }
    const int64_t t0 = esp_timer_get_time();
    synth->render(buf, audioout::DMA_FRAMES);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    if (us > renderUsMax) renderUsMax = us;
    renderUsTotal += us;
    renderFrames += audioout::DMA_FRAMES;
    loadPermille = (uint32_t)(renderUsTotal * RATE / 1000 / renderFrames);  // us per us played, x1000
    audioout::write(buf, audioout::DMA_FRAMES);
    anchor(false);
    // Running dry costs a few ms of silence: say so (at most once a second).
    static uint32_t lastUnderruns = 0;
    static int64_t lastSaid = 0;
    const uint32_t u = audioout::underruns();
    if (u != lastUnderruns && now - lastSaid > 1000000) {
      ESP_LOGW(TAG, "the sound ran dry %lu times so far (the sound task was held up)", (unsigned long)u);
      lastUnderruns = u;
      lastSaid = now;
    }
  }
}

const char *spinName(uint8_t s) { return s == (uint8_t)Spin::Running ? "running" : s == (uint8_t)Spin::Idle ? "idle" : "off"; }

void addBool(settings::Registry &r, const char *key, const char *label, const char *tip, const char *def, int order) {
  settings::Def d;
  d.key = key;
  d.label = label;
  d.tip = tip;
  d.type = settings::Type::Bool;
  d.def = def;
  d.order = order;
  r.add(d);
}

void addSettings() {
  settings::Registry &r = settings::registry();
  r.addGroup({"sound", "Sound", "The drive's mechanical sounds.", "speaker", 30});
  settings::Def d;
  d.key = "sound.volume";
  d.label = "Volume";
  d.tip = "How loud the drive sounds are.";
  d.type = settings::Type::Int;
  d.def = "60";
  d.min = 0;
  d.max = 100;
  d.unit = "%";
  d.order = 1;
  r.add(d);
  addBool(r, "sound.mute", "Mute", "Silence every drive sound.", "off", 2);
  addBool(r, "sound.motor", "Disk spinning", "The quiet sound of the disk turning.", "on", 3);
  d = settings::Def();
  d.key = "sound.spinWhen";
  d.label = "When it spins";
  d.tip = "Only while the computer is using the disk, or all the time a disk is in.";
  d.type = settings::Type::Enum;
  d.def = "motor";
  d.options = {{"motor", "While the computer uses it",
                "Like a real drive: only while the computer runs the disk's motor (recommended)."},
               {"inserted", "Whenever a disk is in",
                "All the time a disk is in, even with no computer connected; a little quieter while it isn't used."}};
  d.order = 4;
  r.add(d);
  d = settings::Def();
  d.key = "sound.spinVol";
  d.label = "Spinning loudness";
  d.tip = "How loud the spinning is compared with the other sounds.";
  d.type = settings::Type::Int;
  d.def = "50";
  d.min = 0;
  d.max = 100;
  d.unit = "%";
  d.order = 5;
  r.add(d);
  addBool(r, "sound.step", "Head steps", "The click of the head moving between tracks.", "on", 6);
  addBool(r, "sound.insert", "Disk insert", "The clunk of a disk going in.", "on", 7);
  addBool(r, "sound.eject", "Disk eject", "The sound of a disk coming out.", "on", 8);
  r.onChange("sound", [](const settings::Def &d, const std::string &v) {
    const bool on = v == "on";
    if (d.key == "sound.volume") volume = atoi(v.c_str());
    else if (d.key == "sound.mute") mute = on;
    else if (d.key == "sound.motor") spinOn = on;
    else if (d.key == "sound.spinWhen") spinAlways = v == "inserted";
    else if (d.key == "sound.spinVol") spinVol = atoi(v.c_str());
    else if (d.key == "sound.step") stepOn = on;
    else if (d.key == "sound.insert") insertOn = on;
    else if (d.key == "sound.eject") ejectOn = on;
    post(Msg());  // wake the task: settings apply at once
  }, true);
}

void print(console::Out &out) {
  out.printf("sound: %s, amplifier %s; spin %s; disk %s, motor %s\n",
             !hwOk ? "NO HARDWARE (the I2S driver didn't start)" : audible() ? "on" : "muted",
             ampOn ? "on" : "asleep", spinName(spinNow), diskIn ? "in" : "out", motorMask ? "on" : "off");
  out.printf("  steps %lu, inserts %lu, ejects %lu, dropped %lu, underruns %lu\n", (unsigned long)nSteps.load(),
             (unsigned long)nInserts.load(), (unsigned long)nEjects.load(), (unsigned long)nDropped.load(),
             (unsigned long)audioout::underruns());
  out.printf("  last eject sound at %lu ms, last insert sound at %lu ms (now %lu)\n",
             (unsigned long)lastEjectMs.load(), (unsigned long)lastInsertMs.load(), (unsigned long)millis());
  out.printf("  synthesiser: %.1f %% of a core while playing, worst block %lu us (a block plays for %lu us)\n",
             loadPermille / 10.0, (unsigned long)renderUsMax.load(),
             (unsigned long)(audioout::DMA_FRAMES * 1000000ull / RATE));
}

bool cmdSound(const console::Args &a, console::Out &out) {
  if (a.size() == 1) {
    print(out);
    return true;
  }
  if (a[1] != "test" || a.size() < 3) return false;
  std::string err;
  if (!test(a[2], a[3].empty() ? 40 : atoi(a[3].c_str()), &err)) {
    out.printf("  ! %s\n", err.c_str());
    return true;
  }
  out.printf("playing: %s%s\n", a[2].c_str(), audible() ? "" : " (silently: the sound is muted or at volume 0)");
  return true;
}

}  // namespace

void begin() {
  const size_t internalBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  addSettings();
  console::add({"sound", "[test spin|step|seek <n>|insert|eject|swap]",
                "drive sounds: state and counters; play one at the current settings",
                "The drive's sounds: what it is playing, and a way to hear each one.", "drive", 0, cmdSound});
  void *mem = heap_caps_malloc(sizeof(dsynth::Synth), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  queue = xQueueCreateWithCaps(QUEUE_LEN, sizeof(Msg), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!mem || !queue) {
    ESP_LOGE(TAG, "no memory: the drive runs without sound");
    if (mem) heap_caps_free(mem);
    if (queue) vQueueDeleteWithCaps(queue);
    queue = nullptr;
    return;
  }
  synth = new (mem) dsynth::Synth();
  hwOk = audioout::begin();
  // Above the web server (5) and the main loop (1) so the samples never run out; below Wi-Fi.
  if (xTaskCreatePinnedToCoreWithCaps(task, "sound", 4096, nullptr, 6, nullptr, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) !=
      pdPASS) {
    ESP_LOGE(TAG, "no sound task: the drive runs without sound");
    hwOk = false;
  }
  CONSOLE.printf("  sound: %s; %d bytes of internal RAM (settings included)\n", hwOk ? "ready" : "NOT AVAILABLE",
                 (int)(internalBefore - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
}

void seek(int from, int to, uint32_t stepUs) {
  Msg m;
  m.kind = Kind::Seek;
  m.from = (int16_t)from;
  m.to = (int16_t)to;
  m.stepUs = stepUs;
  m.us = esp_timer_get_time();
  post(m);
}

bool test(const std::string &what, int steps, std::string *err) {
  if (!hwOk) {
    *err = "The sound hardware isn't answering, so there's nothing to play.";
    return false;
  }
  Msg m;
  m.us = esp_timer_get_time();
  if (what == "spin") {
    m.kind = Kind::TestSpin;
  } else if (what == "step" || what == "seek") {
    if (what == "seek" && (steps < 1 || steps > 80)) {
      *err = "A seek is 1 to 80 steps.";
      return false;
    }
    m.kind = Kind::Seek;
    m.to = (int16_t)(what == "step" ? 1 : steps);
    m.stepUs = TEST_STEP_US;
  } else if (what == "insert") {
    m.kind = Kind::Insert;
  } else if (what == "eject" || what == "swap") {
    m.kind = Kind::Eject;
  } else {
    *err = "Choose one of: spin, step, seek, insert, eject, swap.";
    return false;
  }
  post(m, pdMS_TO_TICKS(20));
  if (what == "swap") {  // an insert 100 ms later: the sequencer still leaves the pause
    m.kind = Kind::Insert;
    m.us += 100000;
    post(m, pdMS_TO_TICKS(20));
  }
  return true;
}

void state(JsonObject out) {
  out["ok"] = hwOk;
  out["audible"] = audible();
  out["volume"] = volume.load();
  out["muted"] = mute.load();
  out["amp"] = ampOn.load();
  out["spin"] = spinName(spinNow);
  out["disk"] = diskIn.load();
  out["motor"] = motorMask.load() != 0;
  JsonObject c = out["counts"].to<JsonObject>();
  c["steps"] = nSteps.load();
  c["inserts"] = nInserts.load();
  c["ejects"] = nEjects.load();
  c["dropped"] = nDropped.load();
  c["underruns"] = audioout::underruns();
  out["lastEjectMs"] = lastEjectMs.load();
  out["lastInsertMs"] = lastInsertMs.load();
}

}  // namespace sound

void soundEvent(evlog::Type type, int32_t a, int32_t b, int32_t c) {
  using T = evlog::Type;
  using namespace sound;
  Msg m;
  switch (type) {
    case T::Motor:
      if (a >= 0 && a < 32) {
        if (b) motorMask.fetch_or(1u << a);
        else motorMask.fetch_and(~(1u << a));
      }
      m.kind = Kind::Wake;  // the spin starts or stops at once
      break;
    case T::Insert:
      if (c) return;  // the disk didn't go in: no sound
      diskIn = true;
      m.kind = Kind::Insert;
      break;
    case T::Eject:
      diskIn = false;
      m.kind = Kind::Eject;
      break;
    default:
      return;
  }
  m.us = esp_timer_get_time();
  post(m);
}
