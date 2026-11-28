// rfid.h - the RFID reader (RC522 on SPI3: main/pins.h) and what tags do (docs/DESIGN.md, "RFID").
//
// A task on core 1 polls the reader every 150 ms (lib/Rc522: WUPA, anticollision, SELECT, HLTA)
// and feeds lib/RfidTracker, which turns reads into Arrived / Left. Only UIDs are read; nothing
// is written to a tag. The loop task (service()) acts on the events, never the USB task:
//   - a known tag arrives: its collection goes in at its disk (rfid.onArrive), unless that disk
//     is already in; lastSeen is saved at most once an hour per tag
//   - an unknown tag arrives: a WebSocket "rfid" message offers to link it; nothing else
//   - the tag leaves: the drive ejects (rfid.onLeave), but only if the collection in the drive is
//     the one that tag put in (or found in) the drive
// The reader may be missing: after 5 failed polls in a row it is "not responding" and init is
// retried every 5 s. `rfid sim <uid>|off` feeds the tracker as if the reader had read it.
#pragma once
#include <ArduinoJson.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace rfid {

// Settings (group rfid), console commands, the reader's pins, and the polling task.
void begin();
// The loop task: acts on tag events (insert, eject, toasts, lastSeen) and refreshes the mapping
// of the tag on the reader when the library changes.
void service();

// The `rfid` state provider (also GET /api/rfid):
// {enabled, reader:{found, ok, state, version, chip, errors, collisions},
//  present:{uid, bytes, atqa, sak, kind, sim, mapped:{coll, collName, disk, of, nickname, trashed}|null}|null,
//  sim}
void state(JsonObject out);

// Simulation: a tag with this UID (8, 14 or 20 hex digits) is on the reader until simulate("").
// False with *err (plain language) for a bad UID or with RFID turned off.
bool simulate(const std::string &uid, std::string *err);

// "E992B029" from "e9:92:b0:29", "E9 92 B0 29", ...; "" if it isn't 4, 7 or 10 bytes of hex.
std::string normaliseUid(const std::string &text);

}  // namespace rfid
