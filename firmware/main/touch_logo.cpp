// touch_logo.cpp - see touch_logo.h.
//
// Threads: the touch sensor is set up and read by the loop task only. Everything shared with other
// tasks (the console, the web) is under `mtx`; settings are cached in atomics.
#include "touch_logo.h"

#include <stdlib.h>

#include <atomic>
#include <mutex>

#include "JsonAlloc.h"
#include "TouchKey.h"
#include "app.h"
#include "console.h"
#include "driver/touch_sens.h"
#include "media.h"
#include "pins.h"
#include "settings_nvs.h"
#include "web_ws.h"

namespace touchlogo {

namespace {

using std::string;

constexpr int CHANNEL = 8;  // touch channel 8 is GPIO8 (pins::TOUCH_LOGO)
constexpr uint32_t READ_MS = 20;
constexpr uint32_t CAL_MS = 3000;           // sampling time of one calibration step
constexpr uint32_t CAL_ABANDONED_MS = 60000;  // a calibration nobody finishes stops blocking the logo
constexpr uint32_t CAL_SETTLE_MS = 500;     // after a calibration: the finger may still be there
constexpr uint32_t TEST_MS = 300000;        // test mode turns itself off
constexpr uint32_t WATCH_EVERY_MS = 100;
// The hardware stops tracking its baseline while the reading is above this, so a finger isn't
// absorbed into it. Used until there is a calibration.
constexpr uint32_t DEFAULT_ACTIVE = 2000;

// The measurement (DESIGN §18, "Interference"): USB traffic to the computer disturbs the reading,
// far more in long measurements. 200 charge cycles and the strongest smoothing keep a disk being
// read from looking like a touch; 500 cycles (before 0.181) didn't.
constexpr uint32_t DEFAULT_CYCLES = 200;
constexpr uint32_t OLD_CYCLES = 500;   // what a calibration without touch.calCycles was made with
constexpr uint32_t SCAN_US = 5000;     // a measurement every 5 ms (each ends in an interrupt)

// ---- settings (cached)
std::atomic<bool> enabled{true}, holdEjects{false};
std::atomic<int32_t> threshold{0};  // the touch level in counts at the current measurement length
std::atomic<int32_t> threshSaved{0};  // touch.thresh, in counts at the calibration's length
std::atomic<uint32_t> cycles{DEFAULT_CYCLES}, calCycles{0}, smoothing{3};
std::atomic<bool> restartWanted{false};  // the measurement changed: the loop task restarts the sensor
std::atomic<uint32_t> tapMs{touchkey::DEFAULT_TAP_MIN_MS}, lockMs{2000};

// A finger's change in counts grows with the measurement's length, so a touch level saved at one
// length is scaled to the current one.
void updateThreshold() {
  const uint32_t base = calCycles.load() ? calCycles.load() : OLD_CYCLES;
  threshold = (int32_t)(((int64_t)threshSaved.load() * cycles.load() + base / 2) / base);
}

// ---- the sensor (loop task only)
touch_sensor_handle_t sensor = nullptr;
touch_channel_handle_t channel = nullptr;
uint32_t activeApplied = DEFAULT_ACTIVE;

// ---- shared, under mtx
std::mutex mtx;
touchkey::Key key;
const char *lockWhy = nullptr;  // why the logo is locked out, for the log; nullptr: say nothing

struct Shared {
  bool ok = false;
  int32_t delta = 0;
  uint32_t smooth = 0, benchmark = 0;
  bool sim = false;
  int32_t simDelta = 0, simNoise = 0;
  uint32_t simN = 0;
  uint32_t simMs = 0, simSince = 0;  // a timed simulation: its length, and its first reading
  bool simStarted = false;
  bool test = false;
  uint32_t testSince = 0;
  const char *lastKind = nullptr;
  uint32_t lastAt = 0;
  uint32_t watchUntil = 0;
  bool watching = false;
} sh;

struct Cal {
  bool open = false;      // from the idle step until saved, cancelled or abandoned
  const char *step = "";  // "idle", "touch"
  bool sampling = false, needRef = false, haveResult = false;
  uint32_t since = 0;  // the step's start, or its end once sampled
  int32_t ref = 0;     // the baseline when the idle step began: both steps are measured from it
  touchkey::Calibration data;
  touchkey::Result result;
} cal;

const char *message(const touchkey::Result &r) {
  switch (r.grade) {
    case touchkey::Grade::Good: return "Good: the logo feels your finger clearly.";
    case touchkey::Grade::Weak: return "Weak: it works, but it may miss light touches.";
    case touchkey::Grade::Unsteady: return "Your finger moved. Hold it still on the logo and try again.";
    default:
      return "The logo hardly notices your finger. Check that the copper tape is pressed flat against the "
             "inside of the case and that its wire reaches GPIO 8.";
  }
}

// ------------------------------------------------------------------ the sensor
bool startSensor() {
  static touch_sensor_sample_config_t sample[1] = {
      TOUCH_SENSOR_V2_DEFAULT_SAMPLE_CONFIG(DEFAULT_CYCLES, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_2V2)};
  sample[0].charge_times = cycles.load();
  touch_sensor_config_t sc = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, sample);
  sc.meas_interval_us = SCAN_US;  // plenty for a reading every 20 ms, and few interrupts
  esp_err_t e = touch_sensor_new_controller(&sc, &sensor);
  touch_channel_config_t cc = {};
  cc.active_thresh[0] = activeApplied;
  cc.charge_speed = TOUCH_CHARGE_SPEED_7;
  cc.init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT;
  if (e == ESP_OK) e = touch_sensor_new_channel(sensor, CHANNEL, &cc, &channel);
  touch_chan_info_t info = {};
  if (e == ESP_OK) e = touch_sensor_get_channel_info(channel, &info);
  if (e == ESP_OK && info.chan_gpio != pins::TOUCH_LOGO) e = ESP_ERR_NOT_SUPPORTED;
  touch_sensor_filter_config_t fc = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
  fc.benchmark.filter_mode = TOUCH_BM_IIR_FILTER_16;  // slow enough that a finger isn't followed
  // The smoothing averages the 5 ms measurements (IIR 1/8: ~40 ms), which takes out most of the
  // USB interference. The denoise channel didn't help with it (0.180), so it stays off.
  fc.data.smooth_filter = (touch_smooth_filter_mode_t)smoothing.load();
  if (e == ESP_OK) e = touch_sensor_config_filter(sensor, &fc);
  if (e == ESP_OK) e = touch_sensor_enable(sensor);
  // A few single scans first, so the first readings are real.
  for (int i = 0; e == ESP_OK && i < 3; i++) e = touch_sensor_trigger_oneshot_scanning(sensor, 500);
  if (e == ESP_OK) e = touch_sensor_start_continuous_scanning(sensor);
  if (e != ESP_OK) CONSOLE.printf("  ! touch logo: the touch sensor didn't start (%s)\n", esp_err_to_name(e));
  return e == ESP_OK;
}

// A new hardware threshold needs the sensor stopped; it also restarts the baseline.
void applyActive(uint32_t active) {
  activeApplied = active;
  touch_channel_config_t cc = {};
  cc.active_thresh[0] = active;
  cc.charge_speed = TOUCH_CHARGE_SPEED_7;
  cc.init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT;
  touch_sensor_stop_continuous_scanning(sensor);
  touch_sensor_disable(sensor);
  esp_err_t e = touch_sensor_reconfig_channel(channel, &cc);
  if (e == ESP_OK) e = touch_sensor_enable(sensor);
  if (e == ESP_OK) e = touch_sensor_start_continuous_scanning(sensor);
  if (e != ESP_OK) CONSOLE.printf("  ! touch logo: the sensor didn't take its new level (%s)\n", esp_err_to_name(e));
}

// A new measurement length or smoothing: the sensor is set up again (and its baseline with it).
void restartSensor(uint32_t active) {
  touch_sensor_stop_continuous_scanning(sensor);
  touch_sensor_disable(sensor);
  touch_sensor_del_channel(channel);
  touch_sensor_del_controller(sensor);
  channel = nullptr;
  sensor = nullptr;
  activeApplied = active;
  const bool ok = startSensor();
  std::lock_guard<std::mutex> l(mtx);
  sh.ok = ok;
  CONSOLE.printf("touch logo: measuring with %lu cycles; touch level %ld\n", (unsigned long)cycles.load(),
                 (long)threshold.load());
}

void resetBaseline() {
  touch_chan_benchmark_config_t b = {};
  b.do_reset = true;
  touch_channel_config_benchmark(channel, &b);
}

// One reading into sh (under mtx).
void readLocked(uint32_t now) {
  if (sh.sim && sh.simMs) {
    if (!sh.simStarted) {
      sh.simStarted = true;
      sh.simSince = now;
    } else if (now - sh.simSince >= sh.simMs) {
      sh.sim = false;
    }
  }
  if (sh.sim) {
    // The noise walks -pp/2, 0, +pp/2, 0: exactly `noise` counts peak to peak.
    const int32_t half = sh.simNoise / 2;
    const int32_t walk[4] = {-half, 0, sh.simNoise - half, 0};
    sh.delta = sh.simDelta + walk[sh.simN++ % 4];
    sh.benchmark = 0;
    sh.smooth = sh.delta > 0 ? (uint32_t)sh.delta : 0;
    return;
  }
  uint32_t smooth = 0, bench = 0;
  if (!sh.ok || touch_channel_read_data(channel, TOUCH_CHAN_DATA_TYPE_SMOOTH, &smooth) != ESP_OK ||
      touch_channel_read_data(channel, TOUCH_CHAN_DATA_TYPE_BENCHMARK, &bench) != ESP_OK) {
    sh.delta = 0;
    sh.smooth = sh.benchmark = 0;
    return;
  }
  sh.smooth = smooth;
  sh.benchmark = bench;
  sh.delta = (int32_t)smooth - (int32_t)bench;  // on the ESP32-S3 a finger raises the reading
}

void sampleCalibrationLocked(uint32_t now) {
  if (!cal.open) return;
  if (!cal.sampling) {
    if (now - cal.since >= CAL_ABANDONED_MS) {
      cal.open = false;
      cal.data.reset();  // the result, if any, stays and can still be saved
    }
    return;
  }
  // Measured from the baseline as the idle step began, not the live one, which may follow a
  // finger that stays on.
  const int32_t level = sh.sim ? sh.delta : (int32_t)sh.smooth;
  if (cal.needRef) {
    cal.needRef = false;
    cal.ref = sh.sim ? 0 : (int32_t)sh.benchmark;
  }
  const int32_t v = level - cal.ref;
  const bool touching = cal.step[0] == 't';
  if (touching) cal.data.touch(v);
  else cal.data.idle(v);
  if (now - cal.since < CAL_MS) return;
  cal.sampling = false;
  cal.since = now;
  if (touching) {
    cal.result = cal.data.result();
    cal.haveResult = true;
    CONSOLE.printf("touch logo: calibration: signal %ld, noise %ld, quality %ld, %s%s\n", (long)cal.result.signal,
                   (long)cal.result.idleNoise, (long)cal.result.quality, touchkey::gradeName(cal.result.grade),
                   cal.result.usable() ? " (not saved yet)" : "");
  }
}

void closeCalibrationLocked(uint32_t now) {
  cal.open = false;
  cal.sampling = false;
  cal.haveResult = false;
  cal.step = "";
  cal.data.reset();
  key.lockout(now + CAL_SETTLE_MS);
  lockWhy = nullptr;
}

// ------------------------------------------------------------------ actions (loop task, no lock)
void act(touchkey::Event ev, bool test, const char *why) {
  using E = touchkey::Event;
  if (ev == E::Ignored) {
    if (why) CONSOLE.printf("touch logo: ignored (a tag just %s)\n", why);
    return;
  }
  if (ev == E::Stuck) {
    CONSOLE.println("touch logo: held for 10 s, ignored until released (check the electrode)");
    return;
  }
  const bool tap = ev == E::Tap;
  if (test) {
    CONSOLE.printf("touch logo: %s (test mode: the disk doesn't change)\n", tap ? "tap" : "hold");
    webws::toast("info", tap ? "Logo: tap" : "Logo: hold");
    return;
  }
  if (tap) {
    CONSOLE.println("touch logo: tap → next disk");
    media::next();  // as a short press of the BOOT button
  } else if (holdEjects.load()) {
    CONSOLE.println("touch logo: hold → eject");
    media::remove();
  } else {
    CONSOLE.println("touch logo: hold → nothing");
  }
}

// ------------------------------------------------------------------ console
void printStatus(console::Out &out) {
  JsonDoc d;
  state(d.to<JsonObject>());
  if (!d["ok"].as<bool>()) out.println("touch: the touch sensor didn't start");
  out.printf("touch: %s, %s; delta %ld (smooth %lu, baseline %lu), touch level %ld, release %ld, %s\n",
             d["enabled"].as<bool>() ? "on" : "off", d["calibrated"].as<bool>() ? "calibrated" : "not calibrated",
             (long)d["delta"].as<int32_t>(), (unsigned long)d["smooth"].as<uint32_t>(),
             (unsigned long)d["benchmark"].as<uint32_t>(), (long)d["thresh"].as<int32_t>(),
             (long)d["release"].as<int32_t>(), d["touched"].as<bool>() ? "touched" : "not touched");
  if (d["test"].as<bool>()) out.println("touch: test mode is on (touches don't change disks)");
  if (d["sim"].as<bool>()) out.println("touch: the reading is simulated (touch sim off)");
  JsonObjectConst r = d["cal"]["result"];
  if (!r.isNull())
    out.printf("touch: last calibration: signal %ld, noise %ld, quality %ld. %s\n", (long)r["signal"].as<int32_t>(),
               (long)r["noise"].as<int32_t>(), (long)r["quality"].as<int32_t>(), r["message"].as<const char *>());
}

bool cmdTouch(const console::Args &a, console::Out &out) {
  const string sub = a[1];
  if (sub.empty()) {
    printStatus(out);
    return true;
  }
  if (sub == "watch") {
    const int s = a.size() > 2 ? atoi(a[2].c_str()) : 10;
    if (s < 1 || s > 600) return false;
    std::lock_guard<std::mutex> l(mtx);
    sh.watching = true;
    sh.watchUntil = millis() + (uint32_t)s * 1000;
    out.printf("touch: watching for %d s (a line every 100 ms in the log)\n", s);
    return true;
  }
  if (sub == "cal") {
    string err, msg;
    if (a[2] == "save") {
      out.printf("touch: %s\n", saveCalibration(&msg, &err) ? msg.c_str() : err.c_str());
      return true;
    }
    if (a[2] != "idle" && a[2] != "touch" && a[2] != "cancel") return false;
    if (!calibrate(a[2], &err)) out.printf("touch: %s\n", err.c_str());
    else if (a[2] == "cancel") out.println("touch: calibration cancelled");
    else out.printf("touch: measuring for 3 s (%s)\n", a[2] == "idle" ? "keep your hands away" : "hold a finger on the logo");
    return true;
  }
  if (sub == "test") {
    if (a[2] != "on" && a[2] != "off") return false;
    setTest(a[2] == "on");
    out.printf("touch: test mode %s\n", a[2].c_str());
    return true;
  }
  if (sub == "sim") {
    if (a.size() < 3) return false;
    if (a[2] == "off") {
      simOff();
      out.println("touch: simulation off");
      return true;
    }
    int32_t delta, noise;
    uint32_t ms = 0;
    {
      std::lock_guard<std::mutex> l(mtx);
      delta = sh.sim ? sh.simDelta : 0;
      noise = sh.sim ? sh.simNoise : 0;
    }
    const bool setNoise = a[2] == "noise";
    const string &v = a[setNoise ? 3 : 2];
    char *end;
    const long n = strtol(v.c_str(), &end, 10);
    if (v.empty() || *end || n < -1000000 || n > 1000000 || (setNoise && n < 0)) return false;
    (setNoise ? noise : delta) = (int32_t)n;
    if (!setNoise && a.size() > 3) {
      const long t = strtol(a[3].c_str(), &end, 10);
      if (*end || t < 1 || t > 60000) return false;
      ms = (uint32_t)t;
    }
    sim(delta, noise, ms);
    out.printf("touch: simulated reading %ld, noise %ld%s\n", (long)delta, (long)noise,
               ms ? (" for " + std::to_string(ms) + " ms").c_str() : "");
    return true;
  }
  return false;
}

// ------------------------------------------------------------------ settings
void addSettings() {
  settings::Registry &r = settings::registry();
  r.addGroup({"touch", "Touch logo", "Touch the Commodore logo on the front to change disks, like pressing the button.",
              "touch", 15});
  settings::Def d;
  d.key = "touch.enabled";
  d.label = "Change disks by touch";
  d.tip = "Change disks by touching the logo.";
  d.type = settings::Type::Bool;
  d.def = "on";
  d.order = 1;
  r.add(d);
  d = {};
  d.key = "touch.hold";
  d.label = "When you hold it";
  d.tip = "What happens when you keep your finger on the logo for 1.5 seconds.";
  d.type = settings::Type::Enum;
  d.def = "nothing";
  d.options = {{"nothing", "Nothing", "Only a tap does something: the next disk."},
               {"eject", "Eject", "Holding the logo takes the disk out."}};
  d.order = 2;
  r.add(d);
  auto number = [&](const char *k, const char *label, const char *tip, const char *def, int64_t min, int64_t max,
                    const char *unit, int order) {
    settings::Def n;
    n.key = k;
    n.label = label;
    n.tip = tip;
    n.type = settings::Type::Int;
    n.def = def;
    n.min = min;
    n.max = max;
    n.unit = unit;
    n.advanced = true;
    n.order = order;
    r.add(n);
  };
  number("touch.thresh", "Touch level",
         "How big a change counts as a touch. Calibrate sets it; 0 means not calibrated.", "0", 0, 65535, "counts", 3);
  number("touch.calThresh", "Calibrated level",
         "The touch level Calibrate measured: the sensitivity slider moves around it. Calibrate sets it.", "0", 0,
         65535, "counts", 4);
  number("touch.quality", "Calibration quality",
         "How clearly the logo felt a finger at the last calibration (8 or more is good). Calibrate sets it.", "0", 0,
         999, "", 5);
  number("touch.tapMs", "Shortest tap", "How long a touch must last to count, so brushing past it does nothing.", "80",
         30, 500, "ms", 6);
  number("touch.lockMs", "Pause after a tag",
         "Ignore the logo for this long after a floppy's tag arrives or leaves, while your hand is at the slot.",
         "2000", 0, 5000, "ms", 7);
  number("touch.cycles", "Measurement length",
         "How long each reading of the logo lasts. Shorter readings are disturbed much less by the USB cable while "
         "the computer reads a disk; 200 is recommended. The touch level follows a change by itself, but calibrate "
         "again afterwards for the best result.",
         "200", 50, 1000, "cycles", 8);
  number("touch.calCycles", "Calibrated at",
         "The measurement length the calibration was made with (0: before this was recorded, which was 500). "
         "Calibrate sets it.",
         "0", 0, 1000, "cycles", 9);
  d = {};
  d.key = "touch.smooth";
  d.label = "Smoothing";
  d.tip = "How much the readings are averaged. More resists interference from the USB cable while a disk is read, "
          "and answers a touch a little later.";
  d.type = settings::Type::Enum;
  d.def = "8";
  d.options = {{"none", "None", "Every reading as it is: the quickest, and the most easily disturbed."},
               {"2", "Light", "An average over about 10 ms."},
               {"4", "Medium", "An average over about 20 ms."},
               {"8", "Strong", "An average over about 40 ms: keeps disk reads from looking like a touch (recommended)."}};
  d.advanced = true;
  d.order = 10;
  r.add(d);
  r.onChange("touch", [](const settings::Def &d, const string &v) {
    if (d.key == "touch.enabled") enabled = v == "on";
    else if (d.key == "touch.hold") holdEjects = v == "eject";
    else if (d.key == "touch.thresh") threshSaved = atoi(v.c_str());
    else if (d.key == "touch.calCycles") calCycles = (uint32_t)atoi(v.c_str());
    else if (d.key == "touch.tapMs") tapMs = (uint32_t)atoi(v.c_str());
    else if (d.key == "touch.lockMs") lockMs = (uint32_t)atoi(v.c_str());
    else if (d.key == "touch.cycles" || d.key == "touch.smooth") {
      if (d.key == "touch.cycles") cycles = (uint32_t)atoi(v.c_str());
      else smoothing = v == "none" ? 0 : v == "2" ? 1 : v == "4" ? 2 : 3;
      restartWanted = true;  // the loop task restarts the sensor (a no-op before it first starts)
    }
    updateThreshold();
  }, true);
}

}  // namespace

// ------------------------------------------------------------------ public
void lockout(bool arrived) {
  const uint32_t ms = lockMs.load();
  if (!ms) return;
  std::lock_guard<std::mutex> l(mtx);
  key.lockout(millis() + ms);
  lockWhy = arrived ? "arrived" : "left";
}

void setTest(bool on) {
  std::lock_guard<std::mutex> l(mtx);
  if (on != sh.test) CONSOLE.printf("touch logo: test mode %s\n", on ? "on: touches don't change disks" : "off");
  sh.test = on;
  sh.testSince = millis();
}

void sim(int32_t delta, int32_t noise, uint32_t ms) {
  std::lock_guard<std::mutex> l(mtx);
  sh.simMs = ms;
  sh.simStarted = false;
  sh.sim = true;
  sh.simDelta = delta;
  sh.simNoise = noise < 0 ? 0 : noise;
}

void simOff() {
  std::lock_guard<std::mutex> l(mtx);
  sh.sim = false;
  sh.simDelta = sh.simNoise = 0;
}

bool calibrate(const string &step, string *err) {
  std::lock_guard<std::mutex> l(mtx);
  const uint32_t now = millis();
  if (step == "cancel") {
    if (cal.open || cal.haveResult) closeCalibrationLocked(now);
    return true;
  }
  if (step != "idle" && step != "touch") {
    *err = "The step is idle, touch or cancel.";
    return false;
  }
  if (!sh.ok && !sh.sim) {
    *err = "The touch sensor wasn't found, so there is nothing to calibrate.";
    return false;
  }
  if (step == "idle") {
    cal.data.reset();
    cal.needRef = true;
    cal.step = "idle";
  } else {
    if (!cal.data.idleCount() || (cal.sampling && cal.step[0] == 'i')) {
      *err = "Measure with nothing touching the logo first.";
      return false;
    }
    cal.data.resetTouch();
    cal.step = "touch";
  }
  cal.open = true;
  cal.sampling = true;
  cal.haveResult = false;
  cal.since = now;
  return true;
}

bool saveCalibration(string *msg, string *err) {
  touchkey::Result r;
  {
    std::lock_guard<std::mutex> l(mtx);
    if (!cal.haveResult) {
      *err = "Calibrate first: measure with nothing touching the logo, then with a finger on it.";
      return false;
    }
    r = cal.result;
    if (!r.usable()) {
      *err = message(r);
      return false;
    }
  }
  // Outside the lock: saving writes flash.
  settings::Registry &reg = settings::registry();
  string e;
  // calCycles first: the touch level that follows is in counts at the current length.
  if (!reg.set("touch.calCycles", std::to_string(cycles.load()), &e) ||
      !reg.set("touch.thresh", std::to_string(r.threshold), &e) ||
      !reg.set("touch.calThresh", std::to_string(r.threshold), &e) ||
      !reg.set("touch.quality", std::to_string(r.quality), &e)) {
    *err = e;
    return false;
  }
  {
    std::lock_guard<std::mutex> l(mtx);
    closeCalibrationLocked(millis());
  }
  *msg = r.grade == touchkey::Grade::Good ? "Calibration saved: the signal is good."
                                          : "Calibration saved. The signal is weak: it may miss light touches.";
  CONSOLE.printf("touch logo: calibrated (touch level %ld, quality %ld)\n", (long)r.threshold, (long)r.quality);
  return true;
}

void state(JsonObject o) {
  std::lock_guard<std::mutex> l(mtx);
  const int32_t th = threshold.load();
  o["ok"] = sh.ok;
  o["enabled"] = enabled.load();
  o["calibrated"] = th > 0;
  o["delta"] = sh.delta;
  o["benchmark"] = sh.benchmark;
  o["smooth"] = sh.smooth;
  o["thresh"] = th;
  o["release"] = (int32_t)((int64_t)th * touchkey::RELEASE_PERCENT / 100);
  o["touched"] = key.touched();
  o["test"] = sh.test;
  o["sim"] = sh.sim;
  if (sh.lastKind) {
    JsonObject last = o["last"].to<JsonObject>();
    last["kind"] = sh.lastKind;
    last["at"] = sh.lastAt;
  } else {
    o["last"] = nullptr;
  }
  if (!cal.open && !cal.haveResult) {
    o["cal"] = nullptr;
    return;
  }
  JsonObject c = o["cal"].to<JsonObject>();
  c["step"] = cal.step;
  const uint32_t done = cal.sampling ? millis() - cal.since : CAL_MS;
  c["progress"] = done >= CAL_MS ? (cal.sampling ? 99 : 100) : done * 100 / CAL_MS;
  if (!cal.haveResult) {
    c["result"] = nullptr;
    return;
  }
  JsonObject r = c["result"].to<JsonObject>();
  r["grade"] = touchkey::gradeName(cal.result.grade);
  r["usable"] = cal.result.usable();
  r["signal"] = cal.result.signal;
  r["noise"] = cal.result.idleNoise;
  r["quality"] = cal.result.quality;
  r["thresh"] = cal.result.threshold;
  r["message"] = message(cal.result);
}

void service() {
  static uint32_t lastRead = 0, lastWatch = 0;
  const uint32_t now = millis();
  if (now - lastRead < READ_MS) return;
  lastRead = now;

  const int32_t th = threshold.load();
  const uint32_t active = th > 0 ? (uint32_t)((int64_t)th * touchkey::RELEASE_PERCENT / 100) : DEFAULT_ACTIVE;
  bool ok;
  {
    std::lock_guard<std::mutex> l(mtx);
    ok = sh.ok;
  }
  if (ok && restartWanted.exchange(false)) {
    restartSensor(active);
    return;  // the next reading is from the restarted sensor
  }
  if (ok && active != activeApplied) {
    applyActive(active);
    return;  // the next reading is from the restarted sensor
  }

  touchkey::Event ev;
  bool test, testExpired = false, watch = false, quiet;
  const char *why;
  int32_t delta;
  uint32_t bench;
  bool touched;
  {
    std::lock_guard<std::mutex> l(mtx);
    readLocked(now);
    sampleCalibrationLocked(now);
    if (sh.test && now - sh.testSince >= TEST_MS) {
      sh.test = false;
      testExpired = true;
    }
    key.setThreshold(th);
    key.setTapMinMs(tapMs.load());
    ev = key.update(now, sh.delta);
    test = sh.test;
    // During a calibration the finger is there to be measured; turned off, the logo says nothing.
    quiet = cal.open || (!test && !enabled.load());
    why = lockWhy;
    if (!quiet && ev != touchkey::Event::None) {
      sh.lastKind = ev == touchkey::Event::Tap     ? "tap"
                    : ev == touchkey::Event::Hold  ? "hold"
                    : ev == touchkey::Event::Stuck ? "stuck"
                                                   : "ignored";
      sh.lastAt = now;
    }
    if (sh.watching && now - lastWatch >= WATCH_EVERY_MS) {
      lastWatch = now;
      watch = true;
      if ((int32_t)(now - sh.watchUntil) >= 0) sh.watching = false;
    }
    delta = sh.delta;
    bench = sh.benchmark;
    touched = key.touched();
  }
  if (testExpired) CONSOLE.println("touch logo: test mode off (after 5 minutes)");
  if (watch)
    CONSOLE.printf("touch: delta %ld baseline %lu %s\n", (long)delta, (unsigned long)bench, touched ? "touched" : "-");
  // Something resting on the logo for 10 s would otherwise stay "touched" for good (the baseline
  // doesn't move while touched): start the baseline again from what's there now. Also while the
  // logo is turned off, or it would be blocked when turned on again.
  if (ev == touchkey::Event::Stuck && ok) resetBaseline();
  if (ev != touchkey::Event::None && !quiet) act(ev, test, why);
}

void begin() {
  addSettings();
  const bool ok = startSensor();  // with the settings just loaded
  restartWanted = false;
  {
    std::lock_guard<std::mutex> l(mtx);
    sh.ok = ok;
  }
  console::add({"touch", "[watch [s]|cal idle|touch|save|cancel|test on|off|sim <delta> [ms]|noise <pp>|off]",
                "touch logo: status, live readings, calibration, test mode, simulation",
                "Show the touch logo's reading and whether it is calibrated.", "diagnostics", console::WEB, cmdTouch});
  if (threshold.load() == 0)
    CONSOLE.println("touch logo: not calibrated (Settings → Touch logo → Calibrate)");
}

}  // namespace touchlogo
