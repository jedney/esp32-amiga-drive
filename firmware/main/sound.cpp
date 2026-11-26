// sound.cpp - see sound.h.
#include "sound.h"

#include <stdlib.h>

#include <atomic>

#include "settings_nvs.h"

namespace sound {

namespace {

// Cached from the settings, so soundEvent() never touches the registry or NVS.
std::atomic<int> volume{60};
std::atomic<bool> mute{false}, motor{true}, step{true}, insert{true}, eject{true};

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

}  // namespace

void begin() {
  settings::Registry &r = settings::registry();
  r.addGroup({"sound", "Sound", "The drive's mechanical sounds (needs the speaker, coming later).", "speaker", 30});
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
  addBool(r, "sound.motor", "Motor hum", "The hum of the disk spinning.", "on", 3);
  addBool(r, "sound.step", "Head steps", "The click of the head moving between tracks.", "on", 4);
  addBool(r, "sound.insert", "Disk insert", "The clunk of a disk going in.", "on", 5);
  addBool(r, "sound.eject", "Disk eject", "The sound of a disk coming out.", "on", 6);
  r.onChange("sound", [](const settings::Def &d, const std::string &v) {
    const bool on = v == "on";
    if (d.key == "sound.volume") volume = atoi(v.c_str());
    else if (d.key == "sound.mute") mute = on;
    else if (d.key == "sound.motor") motor = on;
    else if (d.key == "sound.step") step = on;
    else if (d.key == "sound.insert") insert = on;
    else if (d.key == "sound.eject") eject = on;
  }, true);
}

}  // namespace sound

void soundEvent(evlog::Type type, int32_t a, int32_t b) {
  (void)type;
  (void)a;
  (void)b;
}
