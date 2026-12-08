// webui.h - the web UI's menu manifest and capabilities (GET /api/ui). A firmware module adds
// its page in its own begin(); a page whose `needs` capability is off is left out, so a
// feature's page appears only when the feature exists (an RFID page needs a reader).
#pragma once
#include <ArduinoJson.h>
#include <stdint.h>

namespace webui {

struct Page {
  const char *id;        // "drive"
  const char *title;     // "DF0:"
  const char *tip;       // plain language, shown on hover
  const char *icon;      // "drive"
  const char *module;    // the ES module that draws it: "pages/drive.js"
  int order;             // position in the menu
  const char *needs;     // a capability name, or nullptr = always shown
  const char *level = nullptr;  // "setup": only from the Setup UI level (ui.level); nullptr = every level
};

// Adds a page (or replaces one with the same id). The strings must stay valid (literals).
void addPage(const Page &p);
void setCapability(const char *name, bool on);

// The UI level every browser shows (setting ui.level: "clean", "setup" or "advanced"). The page
// filters the menu and the settings by it; a change bumps rev(), so open pages rebuild their menu.
void setLevel(const char *level);

// {"level":"clean", "pages":[...], "capabilities":{...}}: the pages sorted by order, without those
// whose capability is off; each page has its "level" ("clean" or "setup").
void manifest(JsonObject out);

// Bumps on every change, so a page can tell its menu is out of date.
uint32_t rev();

}  // namespace webui
