// touch_logo.h - touching the logo on the front of the drive (pins::TOUCH_LOGO, touch channel 1)
// changes disks (docs/DESIGN.md, "Front panel").
//
// The ESP32-S3's touch sensor scans on its own, with its filter and baseline tracking on. The loop
// task (service()) reads two registers every 20 ms and feeds lib/TouchKey; a tap does what a short
// BOOT press does, a hold what touch.hold says. Nothing happens until the logo is calibrated
// (touch.thresh > 0), during a calibration, or for touch.lockMs after an RFID tag arrives or
// leaves. Runs on core 1 only: it never touches USB or the media lock.
//
// Test mode (session only, 5 minutes at most) reports taps and holds and does nothing else.
// Simulation replaces the sensor's reading, for tests and for a drive with no electrode.
// Everything below may be called from any task.
#pragma once
#include <ArduinoJson.h>
#include <stdint.h>

#include <string>

namespace touchlogo {

// Settings (group touch), the `touch` command and the touch sensor. A sensor that doesn't start
// is logged and reported (ok: false); the drive runs without it.
void begin();
// The loop task, every pass.
void service();
// A tag arrived on or left the reader: the user's hand is at the slot (`why` finishes the log
// line: "arrived" or "left").
void lockout(bool arrived);

// The `touch` state provider (also GET /api/touch): {ok, enabled, calibrated, delta, benchmark,
// smooth, thresh, release, touched, test, sim, last: {kind, at}|null,
// cal: {step, progress, result: {...}|null}|null}
void state(JsonObject out);

// Calibration: step "idle" (nothing touching) or "touch" (a finger held on the logo) starts 3 s
// of sampling and returns; progress and the result are in state().cal. "cancel" ends it.
// False with *err (plain language).
bool calibrate(const std::string &step, std::string *err);
// Saves the last result as touch.thresh / touch.calThresh / touch.quality. *message says how
// good it was. False with *err when there's no usable result.
bool saveCalibration(std::string *message, std::string *err);

void setTest(bool on);
// Replaces the sensor's reading with `delta` plus `noise` counts peak to peak; simOff() ends it.
// ms > 0: it ends by itself after that long, timed here, for touches of an exact length.
void sim(int32_t delta, int32_t noise, uint32_t ms = 0);
void simOff();

}  // namespace touchlogo
