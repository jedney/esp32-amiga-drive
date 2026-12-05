// sound.h - the drive's sounds (DESIGN "Drive sounds"): the disk spinning, the head stepping,
// a disk going out and in, synthesised by lib/DriveSynth and played through audio_out.
//
// The hooks below run in whichever task the drive operation happened in, including the USB
// protocol task: they only set atomics and post to a queue without waiting (a full queue drops
// the sound and counts it). The `sound` task (core 1, priority 6, PSRAM stack) does the rest.
#pragma once
#include <ArduinoJson.h>
#include <stdint.h>

#include <string>

#include "EventLog.h"

namespace sound {

// Registers the "sound" settings and the `sound` console command, and starts the sound task.
// Call after settings::begin() and before anything can insert a disk.
void begin();

// The protocol's SeekStart: the head is about to step from `from` to `to`, stepUs apart.
void seek(int from, int to, uint32_t stepUs);

// Plays a sound now, at the current settings, whatever is in the drive. what: spin, step,
// seek (steps 1-80), insert, eject, swap. False with *err (plain language) for a bad request.
bool test(const std::string &what, int steps, std::string *err);

// {ok, audible, amp, spin, disk, motor, counts:{steps, inserts, ejects, dropped, underruns},
//  lastEjectMs, lastInsertMs}: the state provider "sound" and GET /api/sound.
void state(JsonObject out);

}  // namespace sound

// type: what happened; a, b, c: the event's first three fields (see evlog::Type): Motor a=unit
// b=on, Insert c=1 failed, Eject. Called by eventlog::post().
void soundEvent(evlog::Type type, int32_t a, int32_t b, int32_t c);
