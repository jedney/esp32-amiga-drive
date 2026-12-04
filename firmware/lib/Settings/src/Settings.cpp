// Settings.cpp - see Settings.h.
#include "Settings.h"

#include <ArduinoJson.h>
#include "JsonAlloc.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

namespace settings {

void *nodeAllocate(size_t n) {
  void *p = jsonalloc::get()->allocate(n);
  if (!p) abort();  // as operator new: out of memory is fatal
  return p;
}
void nodeFree(void *p) { jsonalloc::get()->deallocate(p); }

const char *typeName(Type t) {
  switch (t) {
    case Type::Bool: return "bool";
    case Type::Int: return "int";
    case Type::Enum: return "enum";
    case Type::String: return "string";
    case Type::Text: return "text";
    case Type::Secret: return "secret";
    case Type::StringList: return "list";
  }
  return "?";
}

namespace {

std::string trim(const std::string &s) {
  const size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::string lower(std::string s) {
  for (char &c : s) c = (char)tolower((unsigned char)c);
  return s;
}

bool blank(const char *s) { return !s || !*s; }

std::string labelOf(const Def &d) { return blank(d.label) ? d.key : std::string(d.label); }

std::string withUnit(int64_t v, const Def &d) {
  std::string s = std::to_string(v);
  if (!d.unit.empty()) s += (d.unit == "%" ? "" : " ") + d.unit;
  return s;
}

// pattern: the body of a regex character class, e.g. "a-zA-Z0-9.\-".
bool charAllowed(const std::string &pattern, unsigned char c) {
  if (pattern.empty()) return true;
  for (size_t i = 0; i < pattern.size(); i++) {
    unsigned char lo = (unsigned char)pattern[i];
    if (lo == '\\' && i + 1 < pattern.size()) lo = (unsigned char)pattern[++i];
    unsigned char hi = lo;
    if (i + 2 < pattern.size() && pattern[i + 1] == '-') {
      hi = (unsigned char)pattern[i + 2];
      if (hi == '\\' && i + 3 < pattern.size()) hi = (unsigned char)pattern[++i + 2];
      i += 2;
    }
    if (c >= lo && c <= hi) return true;
  }
  return false;
}

bool parseBool(const std::string &t, bool &v) {
  const std::string s = lower(trim(t));
  if (s == "on" || s == "true" || s == "1" || s == "yes") { v = true; return true; }
  if (s == "off" || s == "false" || s == "0" || s == "no") { v = false; return true; }
  return false;
}

bool parseInt(const std::string &t, int64_t &v) {
  const std::string s = trim(t);
  if (s.empty()) return false;
  char *end = nullptr;
  const long long x = strtoll(s.c_str(), &end, 10);
  if (!end || *end) return false;
  v = x;
  return true;
}

// One line of text: String, Secret or a StringList item.
bool checkLine(const Def &d, const std::string &s, std::string *err) {
  if (s.size() > d.maxLen) {
    if (err) *err = labelOf(d) + " can be at most " + std::to_string(d.maxLen) + " characters long.";
    return false;
  }
  for (unsigned char c : s) {
    if (c < 0x20 || c == 0x7F || !charAllowed(d.pattern, c)) {
      if (err) {
        *err = labelOf(d) + " can't contain ";
        *err += c < 0x20 || c == 0x7F ? std::string("control characters") : "'" + std::string(1, (char)c) + "'";
        *err += ".";
      }
      return false;
    }
  }
  return true;
}

std::vector<std::string> splitList(const std::string &text) {
  std::vector<std::string> items;
  std::string cur;
  for (char c : text + "\n") {
    if (c == '\n' || c == ',') {
      cur = trim(cur);
      if (!cur.empty()) items.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  return items;
}

// A string stored in a document by its address, not copied. ArduinoJson 7 keeps one copy of each
// string it copies and finds it by a linear search of every string copied so far, each its own
// allocation in PSRAM: the ~400 labels, tips and values of GET /api/settings took ~70 ms of CPU in
// the server task, which stopped the main loop (0.142). Only for strings that outlive the
// document: literals (labels, titles and tips must be), and the registry's own strings while
// toJson holds its lock.
JsonString linked(const char *s) { return JsonString(s ? s : "", true); }
JsonString linked(const std::string &s) { return JsonString(s.data(), s.size(), true); }

// For toJson (under the registry's lock): `value` must outlive the document.
void putTyped(JsonVariant dst, const Def &d, const std::string &value) {
  switch (d.type) {
    case Type::Bool: dst.set(value == "on"); break;
    case Type::Int: dst.set((long long)strtoll(value.c_str(), nullptr, 10)); break;
    case Type::StringList: {
      JsonArray a = dst.to<JsonArray>();
      for (const std::string &s : splitList(value)) a.add(s);  // temporaries: copied
      break;
    }
    default: dst.set(linked(value)); break;
  }
}

}  // namespace

void Registry::setStore(Store *s) {
  std::lock_guard<std::mutex> l(mtx_);
  store_ = s;
}

bool Registry::addGroup(const Group &g) {
  std::lock_guard<std::mutex> l(mtx_);
  if (g.id.empty() || !g.title || !*g.title || !g.tip || !*g.tip) {
    rejected_.push_back("group " + g.id + ": needs an id, a title and a plain-language tip");
    return false;
  }
  groups_[g.id] = g;
  return true;
}

std::vector<std::string> Registry::rejected() const {
  std::lock_guard<std::mutex> l(mtx_);
  return rejected_;
}

bool Registry::validateLocked(const Entry &e, const std::string &text, std::string *err, std::string *canonical) const {
  const Def &d = e.def;
  std::string c;
  switch (d.type) {
    case Type::Bool: {
      bool v;
      if (!parseBool(text, v)) {
        if (err) *err = labelOf(d) + " must be on or off.";
        return false;
      }
      c = v ? "on" : "off";
      break;
    }
    case Type::Int: {
      int64_t v;
      if (!parseInt(text, v) || v < d.min || v > d.max) {
        if (err) *err = labelOf(d) + " must be between " + std::to_string(d.min) + " and " + withUnit(d.max, d) + ".";
        return false;
      }
      if (d.step > 1 && (v - d.min) % d.step) {
        if (err) *err = labelOf(d) + " must go up in steps of " + withUnit(d.step, d) + ".";
        return false;
      }
      c = std::to_string(v);
      break;
    }
    case Type::Enum: {
      const std::string t = lower(trim(text));
      for (const Option &o : d.options)
        if (lower(o.value) == t) c = o.value;
      if (c.empty()) {
        if (err) {
          *err = labelOf(d) + " must be one of: ";
          for (size_t i = 0; i < d.options.size(); i++) *err += (i ? ", " : "") + d.options[i].value;
          *err += ".";
        }
        return false;
      }
      break;
    }
    case Type::String:
    case Type::Secret:
      c = d.type == Type::String ? trim(text) : text;
      if (!checkLine(d, c, err)) return false;
      if (d.minLen && c.size() < d.minLen && !(d.type == Type::Secret && c.empty())) {
        if (err) *err = labelOf(d) + " must be at least " + std::to_string(d.minLen) + " characters long.";
        return false;
      }
      if (d.check && !d.check(c, err)) return false;
      break;
    case Type::Text:
      c = text;
      if (c.size() > d.maxLen) {
        if (err) *err = labelOf(d) + " can be at most " + std::to_string(d.maxLen) + " characters long.";
        return false;
      }
      break;
    case Type::StringList: {
      for (std::string item : splitList(text)) {
        if (!checkLine(d, item, err)) return false;
        if (d.check && !d.check(item, err)) return false;
        c += (c.empty() ? "" : "\n") + item;
      }
      break;
    }
  }
  if (canonical) *canonical = c;
  return true;
}

bool Registry::add(const Def &in, std::string *err) {
  Entry e;
  e.def = in;
  Def &d = e.def;
  auto failLocked = [&](const std::string &m) {  // mtx_ held
    const std::string e = d.key + ": " + m;
    if (err) *err = e;
    rejected_.push_back(e);
    return false;
  };
  auto fail = [&](const std::string &m) {
    std::lock_guard<std::mutex> l(mtx_);
    return failLocked(m);
  };
  if (d.key.empty() || d.key.size() > MAX_KEY) return fail("key must be 1 to " + std::to_string(MAX_KEY) + " characters");
  const size_t dot = d.key.find('.');
  if (dot == std::string::npos || dot == 0) return fail("key must be <group>.<name>");
  if (d.group.empty()) d.group = d.key.substr(0, dot);
  if (d.type == Type::Int && (d.min > d.max || d.step < 1)) return fail("bad range");
  if (d.type == Type::Enum && d.options.empty()) return fail("no options");
  if (blank(d.label) || blank(d.tip)) return fail("needs a label and a plain-language tip");

  std::lock_guard<std::mutex> l(mtx_);
  if (entries_.count(d.key)) return failLocked("already registered");
  std::string canon, why;
  if (!validateLocked(e, d.def, &why, &canon)) return failLocked("bad default: " + why);
  d.def = canon;
  e.value = canon;
  std::string stored;
  if (!d.session && store_ && store_->load(d.key, stored) && validateLocked(e, stored, nullptr, &canon)) e.value = canon;
  if (d.type == Type::Text) {  // see BIG_TEXT
    d.def.reserve(BIG_TEXT);
    e.value.reserve(BIG_TEXT);
  }
  entries_.emplace(d.key, std::move(e));
  return true;
}

bool Registry::has(const std::string &key) const {
  std::lock_guard<std::mutex> l(mtx_);
  return entries_.count(key) != 0;
}

const Def *Registry::def(const std::string &key) const {
  std::lock_guard<std::mutex> l(mtx_);
  auto it = entries_.find(key);
  return it == entries_.end() ? nullptr : &it->second.def;
}

std::vector<Group> Registry::groups() const {
  std::lock_guard<std::mutex> l(mtx_);
  std::vector<Group> v;
  for (const auto &g : groups_) v.push_back(g.second);
  std::stable_sort(v.begin(), v.end(), [](const Group &a, const Group &b) { return a.order < b.order; });
  return v;
}

std::vector<Def> Registry::defs() const {
  std::lock_guard<std::mutex> l(mtx_);
  std::vector<Def> v;
  for (const auto &e : entries_) v.push_back(e.second.def);
  auto groupOrder = [&](const std::string &g) {
    auto it = groups_.find(g);
    return it == groups_.end() ? 1 << 30 : it->second.order;
  };
  std::stable_sort(v.begin(), v.end(), [&](const Def &a, const Def &b) {
    const int ga = groupOrder(a.group), gb = groupOrder(b.group);
    if (ga != gb) return ga < gb;
    if (a.group != b.group) return a.group < b.group;
    return a.order < b.order;
  });
  return v;
}

std::string Registry::get(const std::string &key) const {
  std::lock_guard<std::mutex> l(mtx_);
  auto it = entries_.find(key);
  return it == entries_.end() ? std::string() : it->second.value;
}

void Registry::get(const std::string &key, std::string *out) const {
  std::lock_guard<std::mutex> l(mtx_);
  auto it = entries_.find(key);
  if (it == entries_.end()) out->clear();
  else out->assign(it->second.value);
}

int64_t Registry::getInt(const std::string &key) const { return strtoll(get(key).c_str(), nullptr, 10); }
bool Registry::getBool(const std::string &key) const { return get(key) == "on"; }
bool Registry::isSet(const std::string &key) const { return !get(key).empty(); }
std::vector<std::string> Registry::getList(const std::string &key) const { return splitList(get(key)); }

bool Registry::isDefault(const std::string &key) const {
  std::lock_guard<std::mutex> l(mtx_);
  auto it = entries_.find(key);
  return it != entries_.end() && it->second.value == it->second.def.def;
}

bool Registry::validate(const std::string &key, const std::string &text, std::string *err, std::string *canonical) const {
  std::lock_guard<std::mutex> l(mtx_);
  auto it = entries_.find(key);
  if (it == entries_.end()) {
    if (err) *err = "There is no setting called '" + key + "'.";
    return false;
  }
  return validateLocked(it->second, text, err, canonical);
}

bool Registry::apply(const std::string &key, const std::string *text, std::string *err) {
  Def d;
  std::string value;
  {
    std::lock_guard<std::mutex> l(mtx_);
    auto it = entries_.find(key);
    if (it == entries_.end()) {
      if (err) *err = "There is no setting called '" + key + "'.";
      return false;
    }
    Entry &e = it->second;
    if (text) {
      if (!validateLocked(e, *text, err, &value)) return false;
    } else {
      value = e.def.def;
    }
    if (value == e.value && text) return true;  // unchanged: nothing to save or announce
    if (!e.def.session && store_) {
      // Reset, or an empty secret, removes the stored value; otherwise save it.
      const bool erase = !text || (e.def.type == Type::Secret && value.empty());
      if (!(erase ? store_->erase(key) : store_->save(key, value))) {
        if (err) *err = "Couldn't save " + labelOf(e.def) + " (storage error).";
        return false;
      }
    }
    if (value == e.value) return true;
    e.value = value;
    if (e.def.restart) restartNeeded_ = true;
    d = e.def;
  }
  notify(d, value);
  return true;
}

bool Registry::set(const std::string &key, const std::string &text, std::string *err) { return apply(key, &text, err); }
bool Registry::reset(const std::string &key, std::string *err) { return apply(key, nullptr, err); }

void Registry::notify(const Def &d, const std::string &value) {
  std::vector<Callback> run;
  {
    std::lock_guard<std::mutex> l(mtx_);
    for (const auto &c : callbacks_)
      if (c.first == d.key || c.first == d.group || c.first == "*") run.push_back(c.second);
  }
  for (const Callback &cb : run) cb(d, value);
}

void Registry::onChange(const std::string &keyOrGroup, Callback cb, bool now) {
  std::vector<std::pair<Def, std::string>> current;
  {
    std::lock_guard<std::mutex> l(mtx_);
    callbacks_.emplace_back(keyOrGroup, cb);
    if (now)
      for (const auto &e : entries_)
        if (e.first == keyOrGroup || e.second.def.group == keyOrGroup || keyOrGroup == "*")
          current.emplace_back(e.second.def, e.second.value);
  }
  for (const auto &c : current) cb(c.first, c.second);
}

bool Registry::restartNeeded() const {
  std::lock_guard<std::mutex> l(mtx_);
  return restartNeeded_;
}

void Registry::sortedLocked(std::vector<const Group *> &gs, std::vector<const Entry *> &es) const {
  gs.reserve(groups_.size());
  for (const auto &g : groups_) gs.push_back(&g.second);
  std::stable_sort(gs.begin(), gs.end(), [](const Group *a, const Group *b) { return a->order < b->order; });
  es.reserve(entries_.size());
  for (const auto &e : entries_) es.push_back(&e.second);
  auto groupOrder = [&](const std::string &g) {
    auto it = groups_.find(g);
    return it == groups_.end() ? 1 << 30 : it->second.order;
  };
  std::stable_sort(es.begin(), es.end(), [&](const Entry *x, const Entry *y) {
    const Def &a = x->def, &b = y->def;
    const int ga = groupOrder(a.group), gb = groupOrder(b.group);
    if (ga != gb) return ga < gb;
    if (a.group != b.group) return a.group < b.group;
    return a.order < b.order;
  });
}

namespace {

// The JSON writer for toJson: exactly what ArduinoJson's serializeJson writes for toJsonDoc's
// document (TextFormatter, 7.4): `"` `\` and \b \f \n \r \t escaped, a NUL as \u0000, every other
// byte as it is. A linked string (labels, tips, the registry's own strings) is stored as a bare
// pointer, so it ends at its first NUL; a copied one (list items) keeps its length.
struct JsonOut {
  std::string &s;
  void str(const char *p, size_t n) {
    s += '"';
    const char *run = p, *const end = p + n;
    for (; p < end; p++) {
      const char c = *p;
      char e;
      switch (c) {
        case '"': e = '"'; break;
        case '\\': e = '\\'; break;
        case '\b': e = 'b'; break;
        case '\f': e = 'f'; break;
        case '\n': e = 'n'; break;
        case '\r': e = 'r'; break;
        case '\t': e = 't'; break;
        case '\0': e = 0; break;
        default: continue;
      }
      s.append(run, p - run);
      if (e) {
        s += '\\';
        s += e;
      } else {
        s += "\\u0000";
      }
      run = p + 1;
    }
    s.append(run, end - run);
    s += '"';
  }
  void linked(const char *p) { p ? str(p, strlen(p)) : str("", 0); }
  void linked(const std::string &v) { linked(v.c_str()); }
  void num(long long v) { s += std::to_string(v); }
  void boolean(bool b) { s += b ? "true" : "false"; }
  // ,"name": (the first member of an object writes its own {"name":)
  void key(const char *name) {
    s += ",\"";
    s += name;
    s += "\":";
  }
  // A value as putTyped stores it.
  void typed(const Def &d, const std::string &value) {
    switch (d.type) {
      case Type::Bool: boolean(value == "on"); break;
      case Type::Int: num((long long)strtoll(value.c_str(), nullptr, 10)); break;
      case Type::StringList: {
        s += '[';
        bool first = true;
        for (const std::string &item : splitList(value)) {
          if (!first) s += ',';
          first = false;
          str(item.data(), item.size());
        }
        s += ']';
        break;
      }
      default: linked(value); break;
    }
  }
};

}  // namespace

std::string Registry::toJson(bool includeSecrets) const {
  std::string out;
  JsonOut j{out};
  std::lock_guard<std::mutex> l(mtx_);
  out.reserve(256 + entries_.size() * 256);  // ~150 settings, ~27 KB: one allocation, in PSRAM
  std::vector<const Group *> gs;
  std::vector<const Entry *> es;
  sortedLocked(gs, es);
  out += "{\"groups\":[";
  for (size_t i = 0; i < gs.size(); i++) {
    const Group *g = gs[i];
    out += i ? ",{\"id\":" : "{\"id\":";
    j.linked(g->id);
    j.key("title");
    j.linked(g->title);
    j.key("tip");
    j.linked(g->tip);
    j.key("icon");
    j.linked(g->icon);
    j.key("order");
    j.num(g->order);
    out += '}';
  }
  out += "],\"settings\":[";
  for (size_t i = 0; i < es.size(); i++) {
    const Def &d = es[i]->def;
    const std::string &value = es[i]->value;
    out += i ? ",{\"key\":" : "{\"key\":";
    j.linked(d.key);
    j.key("group");
    j.linked(d.group);
    j.key("label");
    j.linked(d.label);
    j.key("tip");
    j.linked(d.tip);
    j.key("type");
    j.linked(typeName(d.type));
    j.key("value");
    if (d.type == Type::Secret && !includeSecrets) {
      out += "{\"set\":";
      j.boolean(!value.empty());
      out += '}';
    } else {
      j.typed(d, value);
      if (d.type != Type::Secret) {
        j.key("default");
        j.typed(d, d.def);
      }
    }
    if (d.type == Type::Int) {
      j.key("min");
      j.num(d.min);
      j.key("max");
      j.num(d.max);
      j.key("step");
      j.num(d.step);
      if (!d.unit.empty()) {
        j.key("unit");
        j.linked(d.unit);
      }
    }
    if (d.type == Type::Enum) {
      j.key("options");
      out += '[';
      for (size_t k = 0; k < d.options.size(); k++) {
        const Option &op = d.options[k];
        out += k ? ",{\"value\":" : "{\"value\":";
        j.linked(op.value);
        j.key("label");
        if (blank(op.label)) j.linked(op.value);
        else j.linked(op.label);
        if (!blank(op.tip)) {
          j.key("tip");
          j.linked(op.tip);
        }
        out += '}';
      }
      out += ']';
    }
    if (d.type == Type::String || d.type == Type::Text || d.type == Type::Secret || d.type == Type::StringList) {
      j.key("maxLen");
      j.num((long long)d.maxLen);
    }
    if (d.minLen && (d.type == Type::String || d.type == Type::Secret)) {
      j.key("minLen");
      j.num((long long)d.minLen);
    }
    if (!d.pattern.empty()) {
      j.key("pattern");
      j.linked(d.pattern);
    }
    if (d.restart) out += ",\"restart\":true";
    if (d.session) out += ",\"session\":true";
    if (d.advanced) out += ",\"advanced\":true";
    j.key("order");
    j.num(d.order);
    out += '}';
  }
  out += "],\"restartNeeded\":";
  j.boolean(restartNeeded_);
  out += '}';
  return out;
}

std::string Registry::toJsonDoc(bool includeSecrets) const {
  // Built under the lock from the entries themselves, and serialised before the lock is released:
  // the strings are linked, not copied (see linked()).
  JsonDoc doc;
  std::lock_guard<std::mutex> l(mtx_);
  std::vector<const Group *> gs;
  std::vector<const Entry *> es;
  sortedLocked(gs, es);
  JsonArray ga = doc["groups"].to<JsonArray>();
  for (const Group *g : gs) {
    JsonObject o = ga.add<JsonObject>();
    o["id"] = linked(g->id);
    o["title"] = linked(g->title);
    o["tip"] = linked(g->tip);
    o["icon"] = linked(g->icon);
    o["order"] = g->order;
  }
  JsonArray sa = doc["settings"].to<JsonArray>();
  for (const Entry *e : es) {
    const Def &d = e->def;
    const std::string &value = e->value;
    JsonObject o = sa.add<JsonObject>();
    o["key"] = linked(d.key);
    o["group"] = linked(d.group);
    o["label"] = linked(d.label);
    o["tip"] = linked(d.tip);
    o["type"] = linked(typeName(d.type));
    if (d.type == Type::Secret && !includeSecrets) {
      o["value"].to<JsonObject>()["set"] = !value.empty();
    } else {
      putTyped(o["value"].to<JsonVariant>(), d, value);
      if (d.type != Type::Secret) putTyped(o["default"].to<JsonVariant>(), d, d.def);
    }
    if (d.type == Type::Int) {
      o["min"] = (long long)d.min;
      o["max"] = (long long)d.max;
      o["step"] = (long long)d.step;
      if (!d.unit.empty()) o["unit"] = linked(d.unit);
    }
    if (d.type == Type::Enum) {
      JsonArray oa = o["options"].to<JsonArray>();
      for (const Option &op : d.options) {
        JsonObject x = oa.add<JsonObject>();
        x["value"] = linked(op.value);
        if (blank(op.label)) x["label"] = linked(op.value);
        else x["label"] = linked(op.label);
        if (!blank(op.tip)) x["tip"] = linked(op.tip);
      }
    }
    if (d.type == Type::String || d.type == Type::Text || d.type == Type::Secret || d.type == Type::StringList)
      o["maxLen"] = d.maxLen;
    if (d.minLen && (d.type == Type::String || d.type == Type::Secret)) o["minLen"] = d.minLen;
    if (!d.pattern.empty()) o["pattern"] = linked(d.pattern);
    if (d.restart) o["restart"] = true;
    if (d.session) o["session"] = true;
    if (d.advanced) o["advanced"] = true;
    o["order"] = d.order;
  }
  doc["restartNeeded"] = restartNeeded_;
  std::string out;
  serializeJson(doc, out);
  return out;
}

namespace {

// A JSON value as setting text. False with *err if the value's type can't be a setting.
bool jsonText(JsonVariantConst v, std::string *text, std::string *err) {
  text->clear();
  if (v.is<bool>()) *text = v.as<bool>() ? "on" : "off";
  else if (v.is<long long>()) *text = std::to_string(v.as<long long>());
  else if (v.is<const char *>()) *text = v.as<const char *>();
  else if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst item : v.as<JsonArrayConst>()) {
      if (!item.is<const char *>()) {
        *err = "list items must be text.";
        return false;
      }
      *text += (text->empty() ? "" : "\n") + std::string(item.as<const char *>());
    }
  } else {
    *err = "unsupported value.";
    return false;
  }
  return true;
}

}  // namespace

std::string Registry::valuesJson(bool includeSecrets) const {
  JsonDoc doc;
  JsonObject o = doc.to<JsonObject>();
  {
    std::lock_guard<std::mutex> l(mtx_);
    std::vector<const Group *> gs;
    std::vector<const Entry *> es;
    sortedLocked(gs, es);
    for (const Entry *e : es) {
      if (e->def.session) continue;
      if (e->def.type == Type::Secret && (!includeSecrets || e->value.empty())) continue;
      putTyped(o[linked(e->def.key)].to<JsonVariant>(), e->def, e->value);
    }
    std::string out;
    serializeJson(doc, out);
    return out;
  }
}

Report Registry::checkJson(const std::string &json) const {
  Report r;
  JsonDoc doc;
  if (deserializeJson(doc, json) || !doc.is<JsonObjectConst>()) {
    r.errors.push_back("The settings must be a JSON object.");
    return r;
  }
  for (JsonPairConst kv : doc.as<JsonObjectConst>()) {
    const std::string key = kv.key().c_str();
    const Def *d = def(key);
    if (!d) {
      r.unknown.push_back(key);
      continue;
    }
    std::string text, err;
    if (kv.value().isNull() || (d->type == Type::Secret && kv.value().is<JsonObjectConst>())) {
      r.applied.push_back(key);
      continue;
    }
    if (!jsonText(kv.value(), &text, &err) || !validate(key, text, &err)) {
      r.errors.push_back(key + ": " + err);
      r.invalid.emplace_back(key, err);
      continue;
    }
    r.applied.push_back(key);
  }
  return r;
}

Report Registry::fromJson(const std::string &json, bool allOrNothing) {
  Report r;
  JsonDoc doc;
  if (deserializeJson(doc, json) || !doc.is<JsonObjectConst>()) {
    r.errors.push_back("The settings must be a JSON object.");
    return r;
  }
  struct Change {
    std::string key, text;
    bool reset;
  };
  std::vector<Change> changes;
  auto fail = [&](const std::string &key, const std::string &msg) {
    r.errors.push_back(key + ": " + msg);
    r.invalid.emplace_back(key, msg);
  };
  // First pass: convert (and, all-or-nothing, validate) every value.
  for (JsonPairConst kv : doc.as<JsonObjectConst>()) {
    const std::string key = kv.key().c_str();
    const Def *d = def(key);
    if (!d) {
      r.unknown.push_back(key);
      if (allOrNothing) fail(key, "There is no setting called '" + key + "'.");
      continue;
    }
    JsonVariantConst v = kv.value();
    if (d->type == Type::Secret && v.is<JsonObjectConst>()) continue;  // {"set":true}: value withheld
    Change c{key, "", v.isNull()};
    std::string err;
    if (!c.reset && !jsonText(v, &c.text, &err)) {
      fail(key, err);
      continue;
    }
    if (allOrNothing && !c.reset && !validate(key, c.text, &err)) {
      fail(key, err);
      continue;
    }
    changes.push_back(c);
  }
  if (allOrNothing && !r.errors.empty()) return r;
  for (const Change &c : changes) {
    std::string err;
    const bool ok = c.reset ? reset(c.key, &err) : set(c.key, c.text, &err);
    if (ok) r.applied.push_back(c.key);
    else fail(c.key, err);
  }
  return r;
}

}  // namespace settings
