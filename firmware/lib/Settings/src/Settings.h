// Settings.h - the settings registry. A firmware module declares a setting once (key, type,
// range, default, label, plain-language tip, ...) and the console (`set`/`get`/`reset`), the web
// API and the web UI's forms all pick it up. Values persist through a Store (NVS on the drive, a
// map in the tests). Plain C++17 + ArduinoJson, no ESP-IDF dependencies. Thread-safe.
#pragma once
#include <stdint.h>

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace settings {

enum class Type { Bool, Int, Enum, String, Text, Secret, StringList };
const char *typeName(Type t);  // "bool", "int", "enum", "string", "text", "secret", "list"

// Labels, titles and tips are `const char *`: the registry keeps the pointer and never copies
// the text, so give it string literals (or other text that lives as long as the registry). The
// firmware runs its constants from PSRAM; copies in std::string took ~8 KB of internal RAM.

// The registry's map nodes (a definition and its value: ~450 bytes each) come from the JSON
// allocator (lib/JsonAlloc), which main/ points at PSRAM: in malloc's internal RAM they took
// ~17 KB. Defined in Settings.cpp.
void *nodeAllocate(size_t n);
void nodeFree(void *p);
template <class T>
struct NodeAlloc {
  using value_type = T;
  NodeAlloc() = default;
  template <class U>
  NodeAlloc(const NodeAlloc<U> &) {}
  T *allocate(size_t n) { return static_cast<T *>(nodeAllocate(n * sizeof(T))); }
  void deallocate(T *p, size_t) { nodeFree(p); }
  template <class U>
  bool operator==(const NodeAlloc<U> &) const { return true; }
  template <class U>
  bool operator!=(const NodeAlloc<U> &) const { return false; }
};

struct Option {
  std::string value;
  const char *label = "", *tip = "";
};
// An enum's options: the array from the same allocator as the nodes.
using Options = std::vector<Option, NodeAlloc<Option>>;

struct Def {
  std::string key;    // "drive.gapMs": group.name. At most MAX_KEY characters (an NVS key).
  std::string group;  // "drive"
  const char *label = "";  // "Eject gap" (not copied: see above)
  const char *tip = "";    // plain language, for the web UI (not copied)
  Type type = Type::String;
  std::string def;    // default, as text
  int64_t min = 0, max = 0, step = 1;  // Int
  std::string unit;                    // Int: "ms", "%"
  Options options;                     // Enum
  size_t maxLen = 64;  // String, Secret, StringList item; Text (the whole text)
  size_t minLen = 0;   // String, Secret: a shorter non-empty value is refused (0 = no minimum).
                       // An empty value is refused too when minLen > 0, except for a Secret
                       // (empty = not set).
  // String, Secret and StringList items: the characters allowed, as the body of a regex
  // character class ("a-z0-9.-"). Empty = any. The web UI uses "[<pattern>]*".
  std::string pattern;
  // String, Secret: the whole value; StringList: each item. Runs after the built-in checks and
  // may rewrite the value into its canonical form (e.g. "192.168.1.7/24" -> "192.168.1.0/24").
  // Returns false with *err (plain language) to refuse it. Must not touch the registry.
  std::function<bool(std::string &value, std::string *err)> check;
  bool restart = false;   // takes effect after a restart
  bool session = false;   // not saved: back to the default after a restart (test aids)
  bool advanced = false;  // hidden behind "Show advanced" in the UI
  int order = 0;          // position within its group
};

struct Group {
  std::string id;
  const char *title = "", *tip = "";  // not copied: see above
  std::string icon;
  int order = 0;
};

// Persistent key/value storage. Values are text.
class Store {
public:
  virtual bool load(const std::string &key, std::string &value) = 0;  // false if not stored
  virtual bool save(const std::string &key, const std::string &value) = 0;
  virtual bool erase(const std::string &key) = 0;  // true if gone (also when it wasn't there)
  virtual ~Store() = default;
};

constexpr size_t MAX_KEY = 15;  // NVS key limit

// Text values (and defaults) are kept in buffers of at least this many bytes: on the drive, an
// allocation above 4 KB goes to PSRAM (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL), so a 3.5 KB label
// brief doesn't take internal RAM, twice.
constexpr size_t BIG_TEXT = 4097;

// ---- unattend.ini (docs/DESIGN.md §20): the settings as an INI file a person edits, and read back.
// Every registered setting (but session ones) is in it by itself, with its label, tip and options:
// a new setting needs nothing here, but firmware/unattend-example.ini must be made again
// (tools/make_unattend_example.py; webtest W63 checks it).
struct IniOptions {
  std::vector<std::string> header;          // comment lines at the top (written after "# ")
  bool example = false;                     // every setting as at its default (the example file)
  std::string placeholder = "{PASSWORD}";   // written instead of every secret
  std::string eol = "\r\n";
};
struct IniEntry {
  std::string section, key, value;  // value: as written, trimmed (quotes and escapes still in it)
  int line = 0;
};
struct IniFile {
  std::vector<IniEntry> entries;
  std::vector<std::string> errors;  // "line N: ..." (lines that aren't a section, a comment or key = value)
};
// Reads the text of an INI file: a UTF-8 BOM, CRLF or LF; '#' or ';' at the start of a line
// begins a comment (no comments after a value, so passwords may hold them); "[section]"; and
// "key = value" (everything after the first '=', trimmed).
IniFile parseIni(const std::string &text);
struct IniCheck {
  std::vector<std::pair<std::string, std::string>> values;  // key, canonical text: what applyIni() sets
  std::vector<std::string> errors;                          // "line N: ..." in plain language
  bool ok() const { return errors.empty(); }
};

// Result of fromJson().
struct Report {
  std::vector<std::string> applied;  // keys set
  std::vector<std::string> unknown;  // keys skipped: no such setting
  std::vector<std::string> errors;   // "key: message"
  std::vector<std::pair<std::string, std::string>> invalid;  // the same errors as (key, message)
  bool ok() const { return errors.empty(); }
};

class Registry {
public:
  // Called after a value is stored, outside the registry lock: (definition, new value).
  using Callback = std::function<void(const Def &, const std::string &)>;

  explicit Registry(Store *store = nullptr) : store_(store) {}
  void setStore(Store *s);

  // A group without a title or tip is refused (and listed in rejected()).
  bool addGroup(const Group &g);
  // Registers a setting and loads its stored value (unless session; an invalid stored value
  // falls back to the default). False, with *err, for a bad definition: key too long or
  // duplicate, no label or plain-language tip (the web UI shows both), a default that fails
  // its own validation, ...
  bool add(const Def &d, std::string *err = nullptr);
  // Every refused addGroup()/add() so far, as "key: why". The firmware checks it once at boot.
  std::vector<std::string> rejected() const;

  bool has(const std::string &key) const;
  const Def *def(const std::string &key) const;  // stays valid: definitions are never removed
  std::vector<Def> defs() const;                  // sorted by group order, order, key
  std::vector<Group> groups() const;              // sorted by order

  std::string get(const std::string &key) const;  // canonical text ("on"/"off", "1500", ...)
  // The same into *out (keeping its buffer: give it one above BIG_TEXT for a long Text value).
  void get(const std::string &key, std::string *out) const;
  int64_t getInt(const std::string &key) const;
  bool getBool(const std::string &key) const;
  bool isSet(const std::string &key) const;      // a non-empty value (for secrets)
  bool isDefault(const std::string &key) const;
  std::vector<std::string> getList(const std::string &key) const;

  // Validates, stores (unless session), then calls the change callbacks. On failure returns
  // false and *err holds a plain-language message.
  bool set(const std::string &key, const std::string &text, std::string *err = nullptr);
  bool reset(const std::string &key, std::string *err = nullptr);  // back to the default
  // Checks a value without setting it. *canonical receives the value as it would be stored.
  bool validate(const std::string &key, const std::string &text, std::string *err,
                std::string *canonical = nullptr) const;

  // keyOrGroup: "drive.gapMs" for one setting, "drive" for every setting in the group, "*" for all.
  // The callback also runs once now with the current value(s) if `now` is true.
  void onChange(const std::string &keyOrGroup, Callback cb, bool now = false);

  // A setting with `restart` changed since boot.
  bool restartNeeded() const;

  // {"groups":[...],"settings":[{key,group,label,tip,type,default,value,...}]}. Secrets show
  // "value":{"set":true|false} unless includeSecrets.
  // Written straight into the string (~27 KB on the drive): an ArduinoJson document of its ~400
  // strings took ~45 ms of CPU in PSRAM (0.142-0.144); toJsonDoc is that version, byte for byte
  // the same output, kept for the tests to compare against (unused in the firmware: not linked).
  std::string toJson(bool includeSecrets = false) const;
  std::string toJsonDoc(bool includeSecrets = false) const;
  // {"key": value, ...}: values as JSON bool/number/string, StringList as an array or text.
  // null resets a setting to its default. A secret given as {"set":...} is skipped.
  // allOrNothing = false: unknown keys are skipped and reported; every valid value is applied
  //   even if others fail.
  // allOrNothing = true (the web API): every value is checked first, and an unknown key is an
  //   error too; if anything fails, nothing is changed.
  Report fromJson(const std::string &json, bool allOrNothing = false);
  // The values alone, as fromJson() takes them ({"key": value, ...}, in the schema's order), for
  // a backup. Session settings are left out, and so are secrets unless includeSecrets (then only
  // the ones that are set, as their text).
  std::string valuesJson(bool includeSecrets = false) const;
  // What fromJson(json) would do, without changing anything: `applied` lists the keys it would
  // set, `unknown` the keys it would skip, `errors`/`invalid` the values it would refuse.
  Report checkJson(const std::string &json) const;

  // unattend.ini. toIni(): the header comments; a [secrets] section first with every secret as
  // the placeholder (commented out when it isn't set); then a section per group in the Settings
  // page's order, each setting with its label, tip and choices in comments, written commented out
  // ("# key = value") while at its default. Session settings are left out.
  std::string toIni(const IniOptions &o) const;
  // Checks every entry of a parsed file (the full key, or a short name inside its own section):
  // unknown or session keys, a key given twice, a value that isn't valid, and the placeholder
  // left in a value are errors. Nothing is changed. Values: bool on/off, numbers, an option's
  // value, text as typed; lists as items separated by commas; Text with \n, \t and \\ escapes;
  // "quotes" around a value keep spaces at its ends.
  IniCheck checkIni(const IniFile &f, const std::string &placeholder = "{PASSWORD}") const;
  // Sets every value of a check without errors (the change callbacks run). The keys set.
  std::vector<std::string> applyIni(const IniCheck &c);
  // Every setting (but session ones) at its default: a drive that hasn't been set up.
  bool allDefault() const;

private:
  struct Entry {
    Def def;
    std::string value;
  };
  bool validateLocked(const Entry &e, const std::string &text, std::string *err, std::string *canonical) const;
  bool atDefaultLocked(const Entry &e) const;  // its value is its default's canonical form
  bool apply(const std::string &key, const std::string *text, std::string *err);
  void notify(const Def &d, const std::string &value);
  // Groups by order, then settings by group order, group, order (stable): the JSON's order. mtx_ held.
  void sortedLocked(std::vector<const Group *> &gs, std::vector<const Entry *> &es) const;

  mutable std::mutex mtx_;
  Store *store_ = nullptr;
  template <class V>
  using Map = std::map<std::string, V, std::less<std::string>, NodeAlloc<std::pair<const std::string, V>>>;
  Map<Entry> entries_;
  Map<Group> groups_;
  std::vector<std::string> rejected_;
  std::vector<std::pair<std::string, Callback>> callbacks_;
  bool restartNeeded_ = false;
};

}  // namespace settings
