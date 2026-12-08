// webui.cpp - see webui.h.
#include "webui.h"

#include <assert.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace webui {

namespace {
std::mutex mtx;
std::vector<Page> pages;
std::map<std::string, bool> caps;
std::string level = "clean";
std::atomic<uint32_t> revision{1};
}  // namespace

void addPage(const Page &p) {
  // Every menu item has a plain-language tip (docs/WEB_UI.md); a page without one is a bug.
  assert(p.id && *p.id && p.title && *p.title && p.tip && *p.tip && p.module && *p.module);
  {
    std::lock_guard<std::mutex> l(mtx);
    auto it = std::find_if(pages.begin(), pages.end(), [&](const Page &x) { return !strcmp(x.id, p.id); });
    if (it != pages.end()) *it = p;
    else pages.push_back(p);
  }
  revision++;
}

void setCapability(const char *name, bool on) {
  {
    std::lock_guard<std::mutex> l(mtx);
    auto it = caps.find(name);
    if (it != caps.end() && it->second == on) return;
    caps[name] = on;
  }
  revision++;
}

void setLevel(const char *l) {
  {
    std::lock_guard<std::mutex> g(mtx);
    if (level == l) return;
    level = l;
  }
  revision++;
}

void manifest(JsonObject out) {
  std::lock_guard<std::mutex> l(mtx);
  out["level"] = level;
  std::vector<Page> sorted = pages;
  std::stable_sort(sorted.begin(), sorted.end(), [](const Page &a, const Page &b) { return a.order < b.order; });
  JsonArray arr = out["pages"].to<JsonArray>();
  for (const Page &p : sorted) {
    if (p.needs) {
      auto it = caps.find(p.needs);
      if (it == caps.end() || !it->second) continue;
    }
    JsonObject o = arr.add<JsonObject>();
    o["id"] = p.id;
    o["title"] = p.title;
    o["tip"] = p.tip;
    o["icon"] = p.icon;
    o["module"] = p.module;
    o["order"] = p.order;
    o["level"] = p.level ? p.level : "clean";
  }
  JsonObject c = out["capabilities"].to<JsonObject>();
  for (const auto &kv : caps) c[kv.first] = kv.second;
}

uint32_t rev() { return revision; }

}  // namespace webui
