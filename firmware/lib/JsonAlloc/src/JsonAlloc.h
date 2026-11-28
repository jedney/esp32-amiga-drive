// JsonAlloc.h - the allocator for every JSON document in the firmware (docs/DESIGN.md, "Memory").
// Plain C++17 + ArduinoJson, no ESP-IDF dependencies; header only.
//
// ArduinoJson allocates each string and each slot pool on its own, so even a large document is
// made of blocks under 4 KB, and malloc keeps those in internal RAM
// (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096): GET /api/settings alone took ~33 KB of it. main/
// sets an allocator that prefers PSRAM, at the start of the main task, before any document is
// made. The native tests leave ArduinoJson's default (malloc).
//
// Declare documents as JsonDoc, never as JsonDocument (which would use malloc). Functions may
// still take a JsonDocument & (a JsonDoc is one).
#pragma once
#include <ArduinoJson.h>

namespace jsonalloc {

inline ArduinoJson::Allocator *&slot() {
  static ArduinoJson::Allocator *a = nullptr;
  return a;
}

// Once, before any document exists (a document frees with the allocator that made it, so a
// change while one is alive is safe, but documents made before it stay where they are).
inline void set(ArduinoJson::Allocator *a) { slot() = a; }

inline ArduinoJson::Allocator *get() {
  ArduinoJson::Allocator *a = slot();
  return a ? a : ArduinoJson::detail::DefaultAllocator::instance();
}

}  // namespace jsonalloc

// A JsonDocument that uses jsonalloc::get().
class JsonDoc : public ArduinoJson::JsonDocument {
 public:
  JsonDoc() : ArduinoJson::JsonDocument(jsonalloc::get()) {}
};
