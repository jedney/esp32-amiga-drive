// Library.cpp - see Library.h.
#include "Library.h"

#include <ArduinoJson.h>
#include "JsonAlloc.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <algorithm>
#include <set>
#include <unordered_map>

namespace library {

namespace {

using std::string;
using std::string_view;

void set(Str &s, string_view v) { s.assign(v.data(), v.size()); }
string S(const Str &s) { return string(s.data(), s.size()); }

bool startsWith(string_view s, string_view p) { return s.substr(0, p.size()) == p; }

bool contains(const Vec<Str> &v, string_view x) {
  for (const Str &s : v)
    if (string_view(s) == x) return true;
  return false;
}

// At most n UTF-8 characters.
string cut(string_view s, size_t n) {
  size_t k = 0, i = 0;
  for (; i < s.size(); i++)
    if (((unsigned char)s[i] & 0xC0) != 0x80 && k++ == n) break;
  return string(s.substr(0, i));
}

string trim(string_view s) {
  size_t a = 0, b = s.size();
  while (a < b && isspace((unsigned char)s[a])) a++;
  while (b > a && isspace((unsigned char)s[b - 1])) b--;
  return string(s.substr(a, b - a));
}

string lower(string_view s) {
  string o(s);
  for (char &c : o) c = (char)tolower((unsigned char)c);
  return o;
}

// UTF-8 characters (bytes that aren't continuation bytes).
size_t chars(string_view s) {
  size_t n = 0;
  for (unsigned char c : s) n += (c & 0xC0) != 0x80;
  return n;
}

bool hasControl(string_view s, bool allowNewlines = false) {
  for (unsigned char c : s)
    if ((c < 0x20 && !(allowNewlines && (c == '\n' || c == '\t' || c == '\r'))) || c == 0x7F) return true;
  return false;
}

bool isHex(string_view s, size_t n) {
  if (s.size() != n) return false;
  for (char c : s)
    if (!isxdigit((unsigned char)c)) return false;
  return true;
}

// "c12" -> 12 (ids are a letter and a counter; anything else sorts last).
unsigned long idNumber(string_view id) {
  if (id.size() < 2) return ~0ul;
  unsigned long n = 0;
  for (char c : id.substr(1)) {
    if (c < '0' || c > '9') return ~0ul;
    n = n * 10 + (unsigned long)(c - '0');
  }
  return n;
}
bool olderId(string_view a, string_view b) {
  const unsigned long x = idNumber(a), y = idNumber(b);
  return x != y ? x < y : a < b;
}

// "d42" / "c7": the prefix and a number.
bool idNumber(string_view id, char prefix, uint32_t *n) {
  if (id.size() < 2 || id.size() > 10 || id[0] != prefix) return false;
  uint32_t v = 0;
  for (size_t i = 1; i < id.size(); i++) {
    if (!isdigit((unsigned char)id[i])) return false;
    v = v * 10 + (uint32_t)(id[i] - '0');
  }
  *n = v;
  return true;
}

// ------------------------------------------------------------------ JSON lines
// Written by hand (compact and deterministic); read with ArduinoJson.
void jstr(string &o, string_view v) {
  o += '"';
  for (unsigned char c : v) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20 || c == 0x7F) {
          char b[8];
          snprintf(b, sizeof b, "\\u%04x", c);
          o += b;
        } else {
          o += (char)c;
        }
    }
  }
  o += '"';
}

struct Line {
  string o;
  explicit Line(const char *type) { o = "{\"t\":\""; o += type; o += '"'; }
  void key(const char *k) { o += ",\""; o += k; o += "\":"; }
  void s(const char *k, string_view v, bool always = false) {
    if (v.empty() && !always) return;
    key(k);
    jstr(o, v);
  }
  void n(const char *k, long long v, bool always = false) {
    if (!v && !always) return;
    key(k);
    o += std::to_string(v);
  }
  void b(const char *k, bool v) {
    if (!v) return;
    key(k);
    o += "true";
  }
  template <class V>
  void list(const char *k, const V &v, bool always = false) {
    if (v.empty() && !always) return;
    key(k);
    o += '[';
    for (size_t i = 0; i < v.size(); i++) {
      if (i) o += ',';
      jstr(o, string_view(v[i]));
    }
    o += ']';
  }
  void raw(const char *k, const string &json) {
    key(k);
    o += json;
  }
  string done() { return o + "}"; }
};

void getS(JsonObjectConst o, const char *k, Str &out) {
  const char *v = o[k] | "";
  set(out, v);
}

void getList(JsonObjectConst o, const char *k, Vec<Str> &out) {
  out.clear();
  for (JsonVariantConst v : o[k].as<JsonArrayConst>()) {
    const char *s = v | "";
    out.emplace_back(s);
  }
}

bool readDisk(JsonObjectConst o, Disk &d) {
  getS(o, "id", d.id);
  getS(o, "name", d.name);
  getS(o, "title", d.title);
  getS(o, "notes", d.notes);
  getList(o, "keywords", d.keywords);
  getS(o, "path", d.path);
  d.bytes = o["bytes"] | 0u;
  d.hd = o["hd"] | false;
  getS(o, "crc32", d.crc32);
  getS(o, "sha1", d.sha1);
  getS(o, "volume", d.volume);
  getS(o, "dos", d.dos);
  d.readOnly = o["readOnly"] | false;
  d.system = o["system"] | false;
  getS(o, "label", d.label);
  getS(o, "publisher", d.publisher);
  d.year = o["year"] | 0;
  JsonObjectConst cat = o["catalogue"];
  d.catalogue.clear();
  d.catalogueDisk = d.catalogueOf = 0;
  if (cat) {
    getS(cat, "id", d.catalogue);
    d.catalogueDisk = cat["disk"] | 0;
    d.catalogueOf = cat["of"] | 0;
  }
  d.catalogueNone = o["catalogueNone"] | false;
  getS(o, "added", d.added);
  getS(o, "updated", d.updated);
  getS(o, "trashed", d.trashed);
  uint32_t n;
  return idNumber(d.id, 'd', &n) && !d.path.empty();
}

bool readCollection(JsonObjectConst o, Collection &c) {
  getS(o, "id", c.id);
  getS(o, "name", c.name);
  getS(o, "title", c.title);
  getS(o, "notes", c.notes);
  getList(o, "disks", c.disks);
  getS(o, "cover", c.cover);
  getS(o, "label", c.label);
  c.order = o["order"] | 0;
  getS(o, "catalogueId", c.catalogueId);
  getS(o, "added", c.added);
  getS(o, "updated", c.updated);
  getS(o, "lastInserted", c.lastInserted);
  getS(o, "trashed", c.trashed);
  uint32_t n;
  return idNumber(c.id, 'c', &n) && !c.name.empty();
}

bool readTag(JsonObjectConst o, Tag &t) {
  getS(o, "uid", t.uid);
  getS(o, "coll", t.coll);
  t.disk = o["disk"] | 1;
  getS(o, "nickname", t.nickname);
  getS(o, "lastSeen", t.lastSeen);
  return !t.uid.empty();
}

string sizeKey(char k, string_view id) {
  string s(1, k);
  s += ':';
  s += id;
  return s;
}

const char *const FAIL_STORAGE = "The library couldn't be saved to the drive's storage, so nothing was changed.";

// The file name without directory, prefix or extension: "/images/dp5.2_1.adf" -> "dp5.2_1".
string stem(string_view path) {
  size_t s = path.find_last_of("/:");
  string_view f = s == string_view::npos ? path : path.substr(s + 1);
  const size_t dot = f.rfind('.');
  if (dot != string_view::npos && dot > 0) f = f.substr(0, dot);
  return string(f);
}

}  // namespace

// ------------------------------------------------------------------ helpers

const char *kindName(Kind k) {
  switch (k) {
    case Kind::Disk: return "disk";
    case Kind::Collection: return "coll";
    default: return "tag";
  }
}

bool parseKind(string_view s, Kind *k) {
  if (s == "disk") *k = Kind::Disk;
  else if (s == "coll" || s == "collection") *k = Kind::Collection;
  else if (s == "tag") *k = Kind::Tag;
  else return false;
  return true;
}

const char *locationOf(string_view path) {
  if (startsWith(path, "sd:")) return "sd";
  if (startsWith(path, "builtin:") || startsWith(path, "embedded:")) return "program";
  return "internal";
}

bool iequals(string_view a, string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
  return true;
}

Disk::Disk(const allocator_type &a)
    : id(a), name(a), title(a), notes(a), keywords(a), path(a), crc32(a), sha1(a), volume(a), dos(a), label(a),
      publisher(a), catalogue(a), added(a), updated(a), trashed(a) {}

Collection::Collection(const allocator_type &a)
    : id(a), name(a), title(a), notes(a), disks(a), cover(a), label(a), catalogueId(a), added(a), updated(a),
      lastInserted(a), trashed(a) {}

Tag::Tag(const allocator_type &a) : uid(a), coll(a), nickname(a), lastSeen(a) {}

string diskLine(const Disk &d) {
  Line l("disk");
  l.s("id", d.id, true);
  l.s("name", d.name, true);
  l.s("title", d.title);
  l.s("notes", d.notes);
  l.list("keywords", d.keywords);
  l.s("path", d.path, true);
  l.n("bytes", d.bytes);
  l.b("hd", d.hd);
  l.s("crc32", d.crc32);
  l.s("sha1", d.sha1);
  l.s("volume", d.volume);
  l.s("dos", d.dos);
  l.b("readOnly", d.readOnly);
  l.b("system", d.system);
  l.s("label", d.label);
  l.s("publisher", d.publisher);
  l.n("year", d.year);
  if (!d.catalogue.empty()) {
    string c = "{\"id\":";
    jstr(c, d.catalogue);
    c += ",\"disk\":" + std::to_string(d.catalogueDisk) + ",\"of\":" + std::to_string(d.catalogueOf) + "}";
    l.raw("catalogue", c);
  }
  l.b("catalogueNone", d.catalogueNone);
  l.s("added", d.added);
  l.s("updated", d.updated);
  l.s("trashed", d.trashed);
  return l.done();
}

string collectionLine(const Collection &c) {
  Line l("coll");
  l.s("id", c.id, true);
  l.s("name", c.name, true);
  l.s("title", c.title);
  l.s("notes", c.notes);
  l.list("disks", c.disks, true);
  l.s("cover", c.cover);
  l.s("label", c.label);
  l.n("order", c.order);
  l.s("catalogueId", c.catalogueId);
  l.s("added", c.added);
  l.s("updated", c.updated);
  l.s("lastInserted", c.lastInserted);
  l.s("trashed", c.trashed);
  return l.done();
}

string tagLine(const Tag &t) {
  Line l("tag");
  l.s("uid", t.uid, true);
  l.s("coll", t.coll, true);
  l.n("disk", t.disk, true);
  l.s("nickname", t.nickname);
  l.s("lastSeen", t.lastSeen);
  return l.done();
}

static string delLine(Kind k, string_view id) {
  Line l("del");
  l.s("kind", kindName(k), true);
  l.s("id", id, true);
  return l.done();
}

string Library::checkName(string_view name, const char *what) {
  if (name.empty()) return string(what) + " can't be empty.";
  if (chars(name) > MAX_NAME) return string(what) + " can be at most 64 characters.";
  if (hasControl(name)) return string(what) + " can't contain control characters.";
  if (name.find(',') != string_view::npos) return string(what) + " can't contain commas.";
  if (trim(name).size() != name.size()) return string(what) + " can't start or end with a space.";
  return "";
}

string Library::checkCatalogueId(string_view id) {
  if (id.empty() || id.size() > MAX_CATALOGUE_ID || hasControl(id))
    return "A catalogue ID is 1 to 128 characters, with no control characters.";
  return "";
}

string Library::checkPath(string_view p) {
  if (p.empty()) return "The disk needs a file.";
  if (p.size() > MAX_PATH) return "The file's path is too long (at most 200 characters).";
  if (hasControl(p) || p.find(',') != string_view::npos) return "File names can't contain commas or control characters.";
  if (startsWith(p, "builtin:") || startsWith(p, "embedded:")) {
    const string_view rest = p.substr(p.find(':') + 1);
    if (rest.empty() || rest.find('/') != string_view::npos) return "That isn't a built-in disk's name.";
    return "";
  }
  string_view f = p;
  if (startsWith(f, "sd:")) f = f.substr(3);
  if (f.empty() || f[0] != '/')
    return "A disk's file must be in the drive's storage (/...), on the SD card (sd:/...), or built in.";
  if (f.back() == '/' || f.find("/../") != string_view::npos || f.find("/./") != string_view::npos ||
      (f.size() >= 3 && f.substr(f.size() - 3) == "/.."))
    return "That isn't a valid file path.";
  return "";
}

string Library::cleanName(string_view raw) {
  string o;
  bool space = false;
  for (unsigned char c : raw) {
    if (c < 0x20 || c == 0x7F || c == ',' || c == ' ' || c == '\t') {
      space = !o.empty();
      continue;
    }
    if (space) o += ' ';
    space = false;
    o += (char)c;
  }
  return trim(cut(o, MAX_NAME));
}

// ------------------------------------------------------------------ Library

Library::Library(std::pmr::memory_resource *mr) : mr_(mr), disks_(mr), colls_(mr), tags_(mr), sizes_(mr) {}

void Library::clear() {
  disks_.clear();
  colls_.clear();
  tags_.clear();
  sizes_.clear();
  live_ = 0;
  nextDisk_ = nextColl_ = 1;
  journalBytes_ = 0;
}

string Library::newId(char prefix) {
  uint32_t &n = prefix == 'd' ? nextDisk_ : nextColl_;
  return string(1, prefix) + std::to_string(n++);
}

void Library::noteId(string_view id) {
  uint32_t n;
  if (idNumber(id, 'd', &n) && n >= nextDisk_) nextDisk_ = n + 1;
  if (idNumber(id, 'c', &n) && n >= nextColl_) nextColl_ = n + 1;
}

void Library::noteSize(const string &key, size_t bytes) {
  auto it = sizes_.find(key);
  if (it != sizes_.end()) {
    live_ -= it->second;
    if (!bytes) {
      sizes_.erase(it);
      return;
    }
    it->second = (uint32_t)bytes;
  } else if (bytes) {
    sizes_.emplace(key, (uint32_t)bytes);
  }
  live_ += bytes;
}

string Library::metaLine() const {
  return "{\"t\":\"meta\",\"v\":" + std::to_string(SCHEMA) + ",\"next\":{\"d\":" + std::to_string(nextDisk_) +
         ",\"c\":" + std::to_string(nextColl_) + "}}";
}

size_t Library::liveBytes() const { return metaLine().size() + 1 + live_; }

Result Library::writeFail() const {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  return Result::fail(Err::Storage, FAIL_STORAGE);
}

bool Library::write(const string &line) {
  if (!locked_.empty() || !sink_ || !sink_->append(line)) return false;
  journalBytes_ += line.size() + 1;
  return true;
}

void Library::storeDisk(const Disk &d) {
  auto it = disks_.find(string_view(d.id));
  if (it == disks_.end()) it = disks_.try_emplace(d.id).first;
  it->second = d;
  noteSize(sizeKey('d', d.id), diskLine(d).size() + 1);
}

void Library::storeCollection(const Collection &c) {
  auto it = colls_.find(string_view(c.id));
  if (it == colls_.end()) it = colls_.try_emplace(c.id).first;
  it->second = c;
  noteSize(sizeKey('c', c.id), collectionLine(c).size() + 1);
}

void Library::storeTag(const Tag &t) {
  auto it = tags_.find(string_view(t.uid));
  if (it == tags_.end()) it = tags_.try_emplace(t.uid).first;
  it->second = t;
  noteSize(sizeKey('t', t.uid), tagLine(t).size() + 1);
}

void Library::erase(Kind k, string_view id) {
  if (k == Kind::Disk) disks_.erase(disks_.find(id));
  else if (k == Kind::Collection) colls_.erase(colls_.find(id));
  else tags_.erase(tags_.find(id));
  noteSize(sizeKey(k == Kind::Disk ? 'd' : k == Kind::Collection ? 'c' : 't', id), 0);
}

// ------------------------------------------------------------------ validation

Result Library::checkDisk(const Disk &d, const Disk *old) const {
  auto bad = [](string m) { return Result::fail(Err::Invalid, std::move(m)); };
  string e = checkName(d.name, "The disk's name");
  if (!e.empty()) return bad(e);
  if (chars(d.title) > MAX_TITLE || hasControl(d.title)) return bad("The title can be at most 128 characters, with no control characters.");
  if (chars(d.publisher) > MAX_TITLE || hasControl(d.publisher)) return bad("The publisher can be at most 128 characters, with no control characters.");
  if (chars(d.notes) > MAX_NOTES || hasControl(d.notes, true)) return bad("Notes can be at most 2000 characters.");
  if (d.keywords.size() > MAX_KEYWORDS) return bad("A disk can have at most 20 keywords.");
  for (const Str &k : d.keywords)
    if (k.empty() || chars(k) > MAX_KEYWORD || hasControl(k) || k.find(',') != Str::npos)
      return bad("Keywords are 1 to 32 characters each, with no commas.");
  if (d.year && (d.year < 1970 || d.year > 2100)) return bad("The year must be between 1970 and 2100.");
  e = checkPath(d.path);
  if (!e.empty()) return bad(e);
  if (old && old->system && string_view(old->path) != string_view(d.path))
    return Result::fail(Err::System, "System disks are part of the firmware: their file can't change.");
  if (!d.crc32.empty() && !isHex(d.crc32, 8)) return bad("A CRC32 is 8 hex digits.");
  if (!d.sha1.empty() && !isHex(d.sha1, 40)) return bad("A SHA-1 is 40 hex digits.");
  if (d.volume.size() > 120 || hasControl(d.volume) || d.dos.size() > 16 || hasControl(d.dos))
    return bad("That volume name or DOS type isn't valid.");
  if (d.label.size() > MAX_PATH || hasControl(d.label)) return bad("That label path isn't valid.");
  if (!d.catalogue.empty()) {
    e = checkCatalogueId(d.catalogue);
    if (!e.empty()) return bad(e);
    if (d.catalogueDisk < 1 || d.catalogueDisk > 24) return bad("The catalogue disk number must be from 1 to 24.");
    if (d.catalogueOf < 0 || d.catalogueOf > 20) return bad("The catalogue's number of disks must be from 0 to 20.");
  }
  if (const Disk *other = diskByPath(d.path))
    if (string_view(other->id) != string_view(d.id))
      return Result::fail(Err::Conflict, "Another disk (" + S(other->name) + ") already uses the file " + S(d.path) + ".");
  return {};
}

Result Library::checkCollection(const Collection &c, const Collection *old) const {
  auto bad = [](string m) { return Result::fail(Err::Invalid, std::move(m)); };
  string e = checkName(c.name, "The collection's name");
  if (!e.empty()) return bad(e);
  if (chars(c.title) > MAX_TITLE || hasControl(c.title)) return bad("The title can be at most 128 characters, with no control characters.");
  if (chars(c.notes) > MAX_NOTES || hasControl(c.notes, true)) return bad("Notes can be at most 2000 characters.");
  if (!c.catalogueId.empty()) {
    e = checkCatalogueId(c.catalogueId);
    if (!e.empty()) return bad(e);
  }
  if (c.label.size() > MAX_PATH || hasControl(c.label)) return bad("That label path isn't valid.");
  if (c.disks.empty() || (int)c.disks.size() > diskset::MAX_DISKS) return bad("A collection holds 1 to 10 disks.");
  for (const Str &id : c.disks) {
    const Disk *d = disk(id);
    if (!d) return bad("There's no disk " + S(id) + ".");
    const bool had = old && contains(old->disks, id);
    if (!d->trashed.empty() && !had) return bad(S(d->name) + " is in the Trashcan. Restore it first.");
  }
  if (const Collection *other = collectionByName(c.name))
    if (string_view(other->id) != string_view(c.id))
      return Result::fail(Err::Conflict, "There's already a collection called '" + S(other->name) + "'.");
  return {};
}

Result Library::checkTag(const Tag &t) const {
  auto bad = [](string m) { return Result::fail(Err::Invalid, std::move(m)); };
  if (!(isHex(t.uid, 8) || isHex(t.uid, 14) || isHex(t.uid, 20)))
    return bad("A tag's ID is 4, 7 or 10 bytes (8, 14 or 20 hex digits).");
  const Collection *c = collection(t.coll);
  if (!c || !c->trashed.empty()) return bad("There's no collection " + S(t.coll) + ".");
  if (t.disk < 1 || t.disk > (int)c->disks.size())
    return bad("Disk " + std::to_string(t.disk) + " isn't in " + S(c->name) + ": it has " +
               std::to_string(c->disks.size()) + (c->disks.size() == 1 ? " disk." : " disks."));
  if (chars(t.nickname) > MAX_NICKNAME || hasControl(t.nickname)) return bad("A tag's nickname can be at most 40 characters.");
  return {};
}

// ------------------------------------------------------------------ writes

Result Library::putDisk(const Disk &in) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  const Disk *old = in.id.empty() ? nullptr : disk(in.id);
  if (!in.id.empty() && !old) return Result::fail(Err::NotFound, "There's no disk " + S(in.id) + ".");
  if (old && !old->trashed.empty()) return Result::fail(Err::Conflict, S(old->name) + " is in the Trashcan. Restore it first.");
  Disk d(in, Alloc(std::pmr::get_default_resource()));
  set(d.name, trim(d.name));
  d.system = startsWith(d.path, "builtin:") || startsWith(d.path, "embedded:");
  if (d.system) d.readOnly = true;
  for (char &c : d.crc32) c = (char)tolower((unsigned char)c);
  for (char &c : d.sha1) c = (char)tolower((unsigned char)c);
  if (d.catalogue.empty()) d.catalogueDisk = d.catalogueOf = 0;
  else d.catalogueNone = false;
  if (!old) set(d.id, "");
  Result r = checkDisk(d, old);
  if (!r.ok()) return r;
  const string t = now();
  if (old) {
    d.added = old->added;
  } else {
    set(d.id, newId('d'));
    set(d.added, t);
  }
  set(d.updated, t);
  d.trashed.clear();
  if (!write(diskLine(d))) {
    if (!old) nextDisk_--;
    return writeFail();
  }
  storeDisk(d);
  r.id = S(d.id);
  return r;
}

Result Library::putCollection(const Collection &in) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  const Collection *old = in.id.empty() ? nullptr : collection(in.id);
  if (!in.id.empty() && !old) return Result::fail(Err::NotFound, "There's no collection " + S(in.id) + ".");
  if (old && !old->trashed.empty()) return Result::fail(Err::Conflict, S(old->name) + " is in the Trashcan. Restore it first.");
  Collection c(in, Alloc(std::pmr::get_default_resource()));
  set(c.name, trim(c.name));
  if (!old) set(c.id, "");
  Result r = checkCollection(c, old);
  if (!r.ok()) return r;
  if (!c.cover.empty() && !contains(c.disks, c.cover)) c.cover.clear();
  const string t = now();
  if (old) {
    c.added = old->added;
    c.lastInserted = old->lastInserted;
    c.label = old->label;  // only setCollectionLabel() changes it
  } else {
    set(c.id, newId('c'));
    set(c.added, t);
    int maxOrder = -1;
    for (const auto &kv : colls_) maxOrder = std::max(maxOrder, kv.second.order);
    c.order = maxOrder + 1;
  }
  set(c.updated, t);
  c.trashed.clear();
  if (!write(collectionLine(c))) {
    if (!old) nextColl_--;
    return writeFail();
  }
  storeCollection(c);
  r.id = S(c.id);
  if (old && !clampTags(r.id, r)) return writeFail();
  return r;
}

bool Library::clampTags(string_view collId, Result &r) {
  const Collection *c = collection(collId);
  if (!c) return true;
  const int last = std::max(1, (int)c->disks.size());
  std::vector<string> uids;
  for (const auto &kv : tags_)
    if (string_view(kv.second.coll) == collId && kv.second.disk > last) uids.push_back(S(kv.first));
  for (const string &u : uids) {
    Tag t(tags_.find(string_view(u))->second);
    const int was = t.disk;
    t.disk = last;
    if (!write(tagLine(t))) return false;
    storeTag(t);
    r.notes.push_back("tag " + u + (t.nickname.empty() ? "" : " (" + S(t.nickname) + ")") + " now points at disk " +
                      std::to_string(last) + " of " + S(c->name) + " (was disk " + std::to_string(was) + ")");
  }
  return true;
}

Result Library::putTag(const Tag &in) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  Tag t(in, Alloc(std::pmr::get_default_resource()));
  for (char &c : t.uid) c = (char)toupper((unsigned char)c);
  set(t.nickname, trim(t.nickname));
  Result r = checkTag(t);
  if (!r.ok()) return r;
  if (!write(tagLine(t))) return writeFail();
  storeTag(t);
  r.id = S(t.uid);
  return r;
}

// ------------------------------------------------------------------ merge (a backup added to what's here)

Result Library::merge(const Library &other, MergeReport *rep, const std::function<bool(const string &)> &fileTaken,
                      const std::function<string(const Disk &)> &fileOf) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  MergeReport local;
  MergeReport &R = rep ? *rep : local;
  auto where = [&](const Disk &d) { return fileOf ? fileOf(d) : S(d.path); };
  std::set<string> assigned;  // file paths given out by this merge
  // Taken: a disk here uses it (in the Trashcan too), a file is there, or this merge gave it out.
  auto pathTaken = [&](const string &p) {
    if (assigned.count(p)) return true;
    for (const auto &kv : disks_)
      if (string_view(kv.second.path) == p) return true;
    return fileTaken && fileTaken(p);
  };
  auto freePath = [&](const string &p, const std::function<bool(const string &)> &taken) {
    if (!taken(p)) return p;
    return storepath::uniquePath(storepath::withSuffix(p, " (restored)"), taken);
  };

  // New ids come after both libraries' ids, so a renumbered record never takes an id that a later
  // record of the other library keeps.
  nextDisk_ = std::max(nextDisk_, other.nextDisk_);
  nextColl_ = std::max(nextColl_, other.nextColl_);

  // ---- disks
  std::map<string, string> diskMap;  // other's id -> id here
  for (const auto &kv : other.disks_) {
    const Disk &o = kv.second;
    const string oid = S(o.id), ofile = where(o);
    const Disk *same = nullptr;
    if (o.trashed.empty())
      if (const Disk *x = diskByPath(o.path))
        if (o.system || (!o.crc32.empty() && x->crc32 == o.crc32 && x->bytes == o.bytes)) same = x;
    if (same) {
      diskMap[oid] = S(same->id);
      if (!o.system) R.files[ofile] = "";
      R.sameDisks++;
      continue;
    }
    Disk d(o, Alloc(std::pmr::get_default_resource()));
    if (disk(oid)) {
      set(d.id, newId('d'));
      R.remapped.push_back("disk " + oid + " (" + S(o.name) + ") is now " + S(d.id));
    } else {
      noteId(oid);
    }
    if (!o.system && d.trashed.empty()) {
      const string p = freePath(S(o.path), pathTaken);
      if (p.empty()) {
        R.skipped.push_back(S(o.name) + ": no free file name for " + S(o.path));
        continue;
      }
      if (p != S(o.path)) R.renamed.push_back(S(o.name) + "'s file is now " + p);
      set(d.path, p);
    }
    // A disk in the Trashcan may share its path with a disk in use (its file is elsewhere).
    const string bad = d.trashed.empty() ? checkDisk(d, nullptr).message : checkPath(d.path);
    if (!bad.empty()) {
      R.skipped.push_back(S(o.name) + ": " + bad);
      continue;
    }
    if (!write(diskLine(d))) return writeFail();
    storeDisk(d);
    diskMap[oid] = S(d.id);
    if (!o.system) {
      const string nfile = where(d);
      assigned.insert(nfile);
      assigned.insert(S(d.path));
      R.files[ofile] = nfile;
    }
    R.disks++;
  }

  // ---- collections
  int base = -1;
  for (const auto &kv : colls_) base = std::max(base, kv.second.order);
  base++;
  std::set<string> labelsTaken;
  for (const auto &kv : colls_)
    if (!kv.second.label.empty()) labelsTaken.insert(S(kv.second.label));
  auto labelTaken = [&](const string &p) { return labelsTaken.count(p) || (fileTaken && fileTaken(p)); };
  // A label's file and its thumbnail, to their places here.
  auto mapLabel = [&](const string &from, const string &to) {
    R.files[from] = to;
    R.files[storepath::labelSibling(from, "thumb")] = to.empty() ? "" : storepath::labelSibling(to, "thumb");
  };
  std::map<string, string> collMap;
  std::vector<const Collection *> theirs;
  for (const auto &kv : other.colls_) theirs.push_back(&kv.second);
  std::sort(theirs.begin(), theirs.end(), [](const Collection *a, const Collection *b) {
    return a->order != b->order ? a->order < b->order : olderId(a->id, b->id);
  });
  for (const Collection *op : theirs) {
    const Collection &o = *op;
    const string oid = S(o.id);
    Collection c(o, Alloc(std::pmr::get_default_resource()));
    c.disks.clear();
    bool lost = false;
    for (const Str &id : o.disks) {
      auto it = diskMap.find(S(id));
      if (it == diskMap.end()) lost = true;
      else c.disks.emplace_back(it->second);
    }
    if (lost || c.disks.empty()) {
      R.skipped.push_back("collection " + S(o.name) + ": not all of its disks could be added");
      continue;
    }
    {
      if (const Collection *here = collectionByName(o.name)) {
        if (o.trashed.empty() && here->disks == c.disks) {
          collMap[oid] = S(here->id);
          R.sameCollections++;
          if (!o.label.empty()) mapLabel(S(o.label), "");  // its label here stays
          continue;
        }
        string n;
        for (int i = 2; i < 1000 && n.empty(); i++) {
          const string suffix = " (" + std::to_string(i) + ")";
          const string cand = trim(cut(o.name, MAX_NAME - suffix.size())) + suffix;
          if (!collectionByName(cand)) n = cand;
        }
        if (n.empty()) {
          R.skipped.push_back("collection " + S(o.name) + ": no free name");
          continue;
        }
        R.renamed.push_back("collection " + S(o.name) + " is now called " + n);
        set(c.name, n);
      }
    }
    if (collection(oid)) {
      set(c.id, newId('c'));
      R.remapped.push_back("collection " + oid + " (" + S(c.name) + ") is now " + S(c.id));
    } else {
      noteId(oid);
    }
    if (!o.label.empty()) {
      const string p = freePath(S(o.label), labelTaken);
      if (p.empty()) {
        R.skipped.push_back(S(c.name) + "'s label: no free file name");
        c.label.clear();
      } else {
        set(c.label, p);
        labelsTaken.insert(p);
        mapLabel(S(o.label), p);
      }
    }
    c.order = base + o.order;
    // The checks a new collection gets (a disk in the Trashcan may stay in one that had it).
    Collection had(c);
    const Result chk = checkCollection(c, &had);
    if (!chk.ok()) {
      R.skipped.push_back("collection " + S(o.name) + ": " + chk.message);
      continue;
    }
    if (!write(collectionLine(c))) return writeFail();
    storeCollection(c);
    collMap[oid] = S(c.id);
    R.collections++;
  }

  // ---- tags
  for (const auto &kv : other.tags_) {
    const Tag &o = kv.second;
    if (const Tag *here = tag(o.uid)) {
      const Collection *hc = collection(here->coll);
      R.skipped.push_back("tag " + S(o.uid) + ": it's linked to " + (hc ? S(hc->name) : S(here->coll)) + " here");
      continue;
    }
    auto it = collMap.find(S(o.coll));
    if (it == collMap.end()) {
      R.skipped.push_back("tag " + S(o.uid) + ": its collection wasn't added");
      continue;
    }
    Tag t(o, Alloc(std::pmr::get_default_resource()));
    set(t.coll, it->second);
    const Collection *c = collection(t.coll);
    if (c && t.disk > (int)c->disks.size()) t.disk = (int)c->disks.size();
    const Result chk = checkTag(t);
    if (!chk.ok()) {
      R.skipped.push_back("tag " + S(o.uid) + ": " + chk.message);
      continue;
    }
    if (!write(tagLine(t))) return writeFail();
    storeTag(t);
    R.tags++;
  }
  return {};
}

Result Library::touchInserted(const string &collId) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  const Collection *c = collection(collId);
  if (!c) return Result::fail(Err::NotFound, "There's no collection " + collId + ".");
  const string t = now();
  if (t.empty()) return {};  // the clock isn't set: nothing worth recording
  Collection n(*c);
  set(n.lastInserted, t);
  if (!write(collectionLine(n))) return writeFail();
  storeCollection(n);
  Result r;
  r.id = collId;
  return r;
}

Result Library::setCollectionLabel(const string &id, const string &path) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  const Collection *c = collection(id);
  if (!c) return Result::fail(Err::NotFound, "There's no collection " + id + ".");
  if (path.size() > MAX_PATH || hasControl(path)) return Result::fail(Err::Invalid, "That label path isn't valid.");
  Collection n(*c);
  set(n.label, path);
  const string t = now();
  if (!t.empty()) set(n.updated, t);
  if (!write(collectionLine(n))) return writeFail();
  storeCollection(n);
  Result r;
  r.id = id;
  return r;
}

Result Library::touchTag(const string &uid) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  const Tag *g = tag(uid);
  if (!g) return Result::fail(Err::NotFound, "There's no tag " + uid + ".");
  const string t = now();
  if (t.empty()) return {};
  Tag n(*g);
  set(n.lastSeen, t);
  if (!write(tagLine(n))) return writeFail();
  storeTag(n);
  Result r;
  r.id = uid;
  return r;
}

Result Library::trash(Kind k, const string &id) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  const string t = now().empty() ? "unknown" : now();  // "trashed" must be non-empty
  if (k == Kind::Disk) {
    const Disk *d = disk(id);
    if (!d) return Result::fail(Err::NotFound, "There's no disk " + id + ".");
    if (d->system) return Result::fail(Err::System, "System disks are part of the firmware and can't be deleted.");
    if (!d->trashed.empty()) return Result::fail(Err::Conflict, S(d->name) + " is already in the Trashcan.");
    Disk n(*d);
    set(n.trashed, t);
    if (!write(diskLine(n))) return writeFail();
    storeDisk(n);
  } else if (k == Kind::Collection) {
    const Collection *c = collection(id);
    if (!c) return Result::fail(Err::NotFound, "There's no collection " + id + ".");
    if (!c->trashed.empty()) return Result::fail(Err::Conflict, S(c->name) + " is already in the Trashcan.");
    Collection n(*c);
    set(n.trashed, t);
    if (!write(collectionLine(n))) return writeFail();
    storeCollection(n);
  } else {
    return Result::fail(Err::Invalid, "Tags don't go to the Trashcan: delete the tag instead.");
  }
  Result r;
  r.id = id;
  return r;
}

string Library::uniqueCollectionName(string_view base, string_view exceptId) const {
  auto taken = [&](string_view n) {
    const Collection *o = collectionByName(n);
    return o && string_view(o->id) != exceptId;
  };
  if (!taken(base)) return string(base);
  for (int i = 1; i < 1000; i++) {
    const string suffix = i == 1 ? " (restored)" : " (restored " + std::to_string(i) + ")";
    const string n = trim(cut(base, MAX_NAME - suffix.size())) + suffix;
    if (!taken(n)) return n;
  }
  return string(base);
}

Result Library::restore(Kind k, const string &id, const string &newPath) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  if (k == Kind::Disk) {
    const Disk *d = disk(id);
    if (!d) return Result::fail(Err::NotFound, "There's no disk " + id + ".");
    if (d->trashed.empty()) return Result::fail(Err::Conflict, S(d->name) + " isn't in the Trashcan.");
    Disk n(*d);
    n.trashed.clear();
    if (!newPath.empty()) set(n.path, newPath);
    const string e = checkPath(n.path);
    if (!e.empty()) return Result::fail(Err::Invalid, e);
    if (const Disk *other = diskByPath(n.path))
      return Result::fail(Err::Conflict, "Another disk (" + S(other->name) + ") already uses the file " + S(n.path) + ".");
    set(n.updated, now());
    if (!write(diskLine(n))) return writeFail();
    storeDisk(n);
  } else if (k == Kind::Collection) {
    const Collection *c = collection(id);
    if (!c) return Result::fail(Err::NotFound, "There's no collection " + id + ".");
    if (c->trashed.empty()) return Result::fail(Err::Conflict, S(c->name) + " isn't in the Trashcan.");
    Collection n(*c);
    n.trashed.clear();
    set(n.name, uniqueCollectionName(n.name, n.id));
    set(n.updated, now());
    if (!write(collectionLine(n))) return writeFail();
    storeCollection(n);
  } else {
    return Result::fail(Err::Invalid, "Tags aren't kept in the Trashcan.");
  }
  Result r;
  r.id = id;
  return r;
}

Result Library::purge(Kind k, const string &id) {
  if (!locked_.empty()) return Result::fail(Err::Locked, locked_);
  Result notes;
  if (k == Kind::Disk) {
    const Disk *d = disk(id);
    if (!d) return Result::fail(Err::NotFound, "There's no disk " + id + ".");
    if (d->system) return Result::fail(Err::System, "System disks are part of the firmware and can't be deleted.");
    // Out of every collection first (trashed ones too), so no collection refers to a lost disk.
    std::vector<string> users;
    for (const auto &kv : colls_)
      if (contains(kv.second.disks, id)) users.push_back(S(kv.first));
    for (const string &cid : users) {
      Collection n(colls_.find(string_view(cid))->second);
      n.disks.erase(std::remove_if(n.disks.begin(), n.disks.end(), [&](const Str &s) { return string_view(s) == id; }),
                    n.disks.end());
      if (string_view(n.cover) == id) n.cover.clear();
      set(n.updated, now());
      if (!write(collectionLine(n))) return writeFail();
      storeCollection(n);
    }
    for (const string &cid : users)
      if (!clampTags(cid, notes)) return writeFail();
  } else if (k == Kind::Collection) {
    if (!collection(id)) return Result::fail(Err::NotFound, "There's no collection " + id + ".");
    std::vector<string> uids;
    for (const auto &kv : tags_)
      if (string_view(kv.second.coll) == id) uids.push_back(S(kv.first));
    for (const string &u : uids) {
      if (!write(delLine(Kind::Tag, u))) return writeFail();
      erase(Kind::Tag, u);
    }
  } else if (!tag(id)) {
    return Result::fail(Err::NotFound, "There's no tag " + id + ".");
  }
  if (!write(delLine(k, id))) return writeFail();
  erase(k, id);
  Result r;
  r.id = id;
  r.notes = std::move(notes.notes);
  return r;
}

// ------------------------------------------------------------------ reads

const Disk *Library::disk(string_view id) const {
  auto it = disks_.find(id);
  return it == disks_.end() ? nullptr : &it->second;
}

const Collection *Library::collection(string_view id) const {
  auto it = colls_.find(id);
  return it == colls_.end() ? nullptr : &it->second;
}

const Tag *Library::tag(string_view uid) const {
  auto it = tags_.find(uid);
  return it == tags_.end() ? nullptr : &it->second;
}

const Collection *Library::collectionByName(string_view name) const {
  const string n = trim(name);
  for (const auto &kv : colls_)
    if (kv.second.trashed.empty() && iequals(kv.second.name, n)) return &kv.second;
  return nullptr;
}

const Disk *Library::diskByPath(string_view path) const {
  for (const auto &kv : disks_)
    if (kv.second.trashed.empty() && string_view(kv.second.path) == path) return &kv.second;
  return nullptr;
}

static bool byName(const Disk *a, const Disk *b) {
  const int c = strcasecmp(a->name.c_str(), b->name.c_str());
  if (c) return c < 0;
  return a->id.size() != b->id.size() ? a->id.size() < b->id.size() : a->id < b->id;
}

static bool byOrder(const Collection *a, const Collection *b) {
  if (a->order != b->order) return a->order < b->order;
  const int c = strcasecmp(a->name.c_str(), b->name.c_str());
  return c ? c < 0 : a->id < b->id;
}

std::vector<const Disk *> Library::disks(bool trashed) const {
  std::vector<const Disk *> v;
  for (const auto &kv : disks_)
    if (kv.second.trashed.empty() != trashed) v.push_back(&kv.second);
  std::sort(v.begin(), v.end(), byName);
  return v;
}

std::vector<const Collection *> Library::collections(bool trashed) const {
  std::vector<const Collection *> v;
  for (const auto &kv : colls_)
    if (kv.second.trashed.empty() != trashed) v.push_back(&kv.second);
  std::sort(v.begin(), v.end(), byOrder);
  return v;
}

std::vector<const Tag *> Library::tags() const {
  std::vector<const Tag *> v;
  for (const auto &kv : tags_) v.push_back(&kv.second);
  return v;
}

std::vector<const Collection *> Library::collectionsUsing(string_view diskId) const {
  std::vector<const Collection *> v;
  for (const auto &kv : colls_)
    if (kv.second.trashed.empty() && contains(kv.second.disks, diskId)) v.push_back(&kv.second);
  std::sort(v.begin(), v.end(), byOrder);
  return v;
}

size_t Library::diskCount(bool trashed) const {
  size_t n = 0;
  for (const auto &kv : disks_) n += kv.second.trashed.empty() != trashed;
  return n;
}

size_t Library::collectionCount(bool trashed) const {
  size_t n = 0;
  for (const auto &kv : colls_) n += kv.second.trashed.empty() != trashed;
  return n;
}

string Library::blockedReason(const Collection &c) const {
  if (c.disks.empty()) return "The collection " + S(c.name) + " has no disks.";
  for (const Str &id : c.disks) {
    const Disk *d = disk(id);
    if (!d) return "A disk of " + S(c.name) + " no longer exists. Remove it from the collection.";
    if (!d->trashed.empty())
      return S(d->name) + " (a disk of " + S(c.name) + ") is in the Trashcan. Restore it, or remove it from the collection.";
  }
  return "";
}

// ------------------------------------------------------------ where files belong

const Collection *Library::homeOf(string_view diskId) const {
  const Disk *d = disk(diskId);
  if (!d || d->system) return nullptr;
  const Collection *live = nullptr, *trashed = nullptr;
  for (const auto &kv : colls_) {
    const Collection &c = kv.second;
    if (!contains(c.disks, diskId)) continue;
    const Collection *&best = c.trashed.empty() ? live : trashed;
    if (!best || olderId(c.id, best->id)) best = &c;
  }
  return live ? live : trashed;
}

std::map<string, string> Library::folders() const {
  std::vector<const Collection *> order;
  for (const auto &kv : colls_) order.push_back(&kv.second);
  std::sort(order.begin(), order.end(), [](const Collection *a, const Collection *b) {
    if (a->trashed.empty() != b->trashed.empty()) return a->trashed.empty();
    return olderId(a->id, b->id);
  });
  std::map<string, string> out;
  std::map<string, bool> taken;  // lower case
  for (const Collection *c : order) {
    string f = storepath::safeFolderName(S(c->name));
    if (f.empty()) f = S(c->id);
    if (taken.count(lower(f))) f = storepath::safeFolderName(f.substr(0, 90) + " (" + S(c->id) + ")");
    taken[lower(f)] = true;
    out[S(c->id)] = f;
  }
  return out;
}

string Library::placeFor(const Disk &d, const string &imagesDir, const std::map<string, string> &folders) const {
  if (d.system || !d.trashed.empty()) return "";
  const string file(storepath::fileName(d.path));
  if (file.empty()) return "";
  const Collection *home = homeOf(d.id);
  if (!home) return storepath::join(imagesDir, file);
  const auto it = folders.find(S(home->id));
  return it == folders.end() ? storepath::join(imagesDir, file) : storepath::join(storepath::join(imagesDir, it->second), file);
}

string Library::labelPlaceFor(const Collection &c, const string &labelsDir, const std::map<string, string> &folders) const {
  if (c.label.empty()) return "";
  const auto it = folders.find(S(c.id));
  if (it == folders.end()) return "";
  return storepath::labelFile(labelsDir, it->second, storepath::pictureExt(storepath::fileName(c.label)));
}

std::vector<std::pair<string, string>> Library::sharedFileDisks() const {
  std::vector<std::pair<string, string>> out;
  for (const auto &kv : colls_) {
    const Collection &c = kv.second;
    if (!c.trashed.empty()) continue;
    for (const Str &id : c.disks) {
      const Disk *d = disk(id);
      if (!d || d->system || !d->trashed.empty()) continue;
      const Collection *home = homeOf(id);
      if (home && string_view(home->id) != string_view(c.id)) out.emplace_back(S(c.id), S(id));
    }
  }
  return out;
}

namespace {
std::vector<string> words(const string &q) {
  std::vector<string> w;
  string cur;
  for (char c : q) {
    if (isspace((unsigned char)c)) {
      if (!cur.empty()) w.push_back(lower(cur));
      cur.clear();
    } else {
      cur += c;
    }
  }
  if (!cur.empty()) w.push_back(lower(cur));
  return w;
}
}  // namespace

std::vector<string> Library::search(const string &query, const Filter &f,
                                    const std::function<bool(const Disk &)> &missing) const {
  const std::vector<string> w = words(query);
  const string q = lower(trim(query));
  // Collection names per disk, once.
  std::unordered_map<string, string> collNames;
  for (const auto &kv : colls_) {
    if (!kv.second.trashed.empty()) continue;
    for (const Str &id : kv.second.disks) {
      string &s = collNames[S(id)];
      s += '\n';
      s += lower(kv.second.name);
    }
  }
  struct Hit {
    int rank;
    const Disk *d;
  };
  std::vector<Hit> hits;
  for (const auto &kv : disks_) {
    const Disk &d = kv.second;
    if (!d.trashed.empty()) continue;
    auto cn = collNames.find(S(d.id));
    const bool assigned = cn != collNames.end();
    if (f.unassigned && assigned) continue;
    if (f.hd >= 0 && d.hd != (f.hd == 1)) continue;
    if (f.readOnly >= 0 && (d.readOnly || d.system) != (f.readOnly == 1)) continue;
    if (f.location != Filter::Location::Any) {
      const char *loc = locationOf(d.path);
      const char *want = f.location == Filter::Location::Internal ? "internal" : f.location == Filter::Location::Sd ? "sd" : "program";
      if (strcmp(loc, want) != 0) continue;
    }
    if (f.missing >= 0 && (missing ? missing(d) : false) != (f.missing == 1)) continue;
    const string name = lower(d.name);
    if (!w.empty()) {
      string hay = name + '\n' + lower(d.title) + '\n' + lower(d.volume) + '\n' + lower(d.notes) + '\n' + lower(d.publisher);
      const size_t slash = d.path.find_last_of("/:");  // the file name (people know disks by it too)
      hay += '\n' + lower(string_view(d.path).substr(slash == Str::npos ? 0 : slash + 1));
      for (const Str &k : d.keywords) hay += '\n' + lower(k);
      if (assigned) hay += cn->second;
      bool all = true;
      for (const string &t : w)
        if (hay.find(t) == string::npos) {
          all = false;
          break;
        }
      if (!all) continue;
    }
    hits.push_back({q.empty() ? 2 : name == q ? 0 : startsWith(name, q) ? 1 : 2, &d});
  }
  std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.rank != b.rank ? a.rank < b.rank : byName(a.d, b.d); });
  std::vector<string> ids;
  ids.reserve(hits.size());
  for (const Hit &h : hits) ids.push_back(S(h.d->id));
  return ids;
}

std::vector<string> Library::searchCollections(const string &query) const {
  const std::vector<string> w = words(query);
  std::vector<string> ids;
  for (const Collection *c : collections()) {
    if (!w.empty()) {
      string hay = lower(c->name) + '\n' + lower(c->title) + '\n' + lower(c->notes);
      for (const Str &id : c->disks)
        if (const Disk *d = disk(id)) hay += '\n' + lower(d->name) + '\n' + lower(d->volume);
      bool all = true;
      for (const string &t : w)
        if (hay.find(t) == string::npos) {
          all = false;
          break;
        }
      if (!all) continue;
    }
    ids.push_back(S(c->id));
  }
  return ids;
}

// ------------------------------------------------------------------ journal

bool Library::applyRecord(const void *obj, string *err) {
  JsonObjectConst o = *(const JsonObjectConst *)obj;
  const string t = o["t"] | "";
  if (t == "disk") {
    Disk d;
    if (!readDisk(o, d)) {
      *err = "a disk without a valid id or path";
      return false;
    }
    noteId(d.id);
    storeDisk(d);
  } else if (t == "coll") {
    Collection c;
    if (!readCollection(o, c)) {
      *err = "a collection without a valid id or name";
      return false;
    }
    noteId(c.id);
    storeCollection(c);
  } else if (t == "tag") {
    Tag g;
    if (!readTag(o, g)) {
      *err = "a tag without a UID";
      return false;
    }
    storeTag(g);
  } else if (t == "del") {
    Kind k;
    const string id = o["id"] | "";
    if (!parseKind(o["kind"] | "", &k) || id.empty()) {
      *err = "a deletion without a kind or id";
      return false;
    }
    noteId(id);
    if ((k == Kind::Disk && disk(id)) || (k == Kind::Collection && collection(id)) || (k == Kind::Tag && tag(id))) erase(k, id);
  } else if (t == "meta") {
    // handled by replay()
  } else {
    *err = "an unknown record type";
    return false;
  }
  return true;
}

ReplayReport Library::replay(const std::function<bool(string &line)> &next) {
  clear();
  ReplayReport rep;
  string line;
  while (next(line)) {
    rep.lines++;
    rep.bytes += line.size() + 1;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (trim(line).empty()) continue;
    JsonDoc doc;
    string err;
    bool ok = !deserializeJson(doc, line) && doc.is<JsonObjectConst>();
    if (ok && string(doc["t"] | "") == "meta") {
      // The schema version and the id counters.
      const int v = doc["v"] | 0;
      if (v > SCHEMA) {
        clear();
        rep.ok = false;
        rep.error = "The library was saved by newer firmware (format " + std::to_string(v) +
                    "; this firmware reads format " + std::to_string(SCHEMA) +
                    "). It is left as it is: update the firmware to use it.";
        return rep;
      }
      const uint32_t d = doc["next"]["d"] | 0u, c = doc["next"]["c"] | 0u;
      if (d > nextDisk_) nextDisk_ = d;
      if (c > nextColl_) nextColl_ = c;
      continue;
    }
    if (ok) {
      const JsonObjectConst o = doc.as<JsonObjectConst>();
      ok = applyRecord(&o, &err);
    }
    if (ok) {
      rep.records++;
    } else {
      rep.skipped++;
      if (rep.skippedLines.size() < 20) rep.skippedLines.push_back(rep.lines);
    }
  }
  journalBytes_ = rep.bytes;
  return rep;
}

size_t Library::compact(const std::function<void(const string &line)> &emit) const {
  size_t bytes = 0;
  auto out = [&](const string &l) {
    emit(l);
    bytes += l.size() + 1;
  };
  out(metaLine());
  for (const auto &kv : disks_) out(diskLine(kv.second));
  for (const auto &kv : colls_) out(collectionLine(kv.second));
  for (const auto &kv : tags_) out(tagLine(kv.second));
  return bytes;
}

// ------------------------------------------------------------------ disks.txt

diskset::ParseResult Library::toSets() const {
  diskset::ParseResult r;
  for (const Collection *c : collections()) {
    diskset::SetDef s;
    s.name = S(c->name);
    s.id = S(c->id);
    s.blocked = blockedReason(*c);
    for (const Str &id : c->disks) {
      diskset::DiskRef ref;
      if (const Disk *d = disk(id)) {
        ref.path = S(d->path);
        ref.readOnly = d->readOnly || d->system;
      }
      s.disks.push_back(ref);
    }
    if (!s.blocked.empty()) r.warnings.push_back(s.blocked);
    r.sets.push_back(std::move(s));
  }
  return r;
}

ImportReport Library::importDisksTxt(const char *text) {
  ImportReport rep;
  const diskset::ParseResult p = diskset::parse(text);
  rep.warnings = p.warnings;
  for (const diskset::SetDef &sd : p.sets) {
    std::vector<string> ids;
    for (const diskset::DiskRef &ref : sd.disks) {
      string e = checkPath(ref.path);
      if (!e.empty()) {
        rep.warnings.push_back(sd.name + ": " + ref.path + ": " + e);
        continue;
      }
      const Disk *d = diskByPath(ref.path);
      if (!d) {
        Disk n;
        set(n.path, ref.path);
        string name = cleanName(stem(ref.path));
        set(n.name, name.empty() ? "Disk" : name);
        n.readOnly = ref.readOnly;
        Result r = putDisk(n);
        if (!r.ok()) {
          rep.warnings.push_back(sd.name + ": " + ref.path + ": " + r.message);
          continue;
        }
        rep.disksAdded++;
        ids.push_back(r.id);
      } else {
        if (ref.readOnly && !d->readOnly) {
          Disk n(*d);
          n.readOnly = true;
          putDisk(n);
        }
        ids.push_back(S(d->id));
      }
    }
    if (ids.empty()) continue;  // parse() already warned about a set with no usable disks
    const string e = checkName(sd.name, "The collection's name");
    if (!e.empty()) {
      rep.warnings.push_back(sd.name + ": " + e);
      continue;
    }
    Collection c;
    for (const string &id : ids) c.disks.emplace_back(id);
    if (const Collection *old = collectionByName(sd.name)) {
      if (std::equal(old->disks.begin(), old->disks.end(), c.disks.begin(), c.disks.end())) {
        rep.collectionsUnchanged++;
        continue;
      }
      Collection n(*old);
      n.disks = c.disks;
      Result r = putCollection(n);
      if (r.ok()) rep.collectionsUpdated++;
      else rep.warnings.push_back(sd.name + ": " + r.message);
    } else {
      set(c.name, sd.name);
      Result r = putCollection(c);
      if (r.ok()) rep.collectionsAdded++;
      else rep.warnings.push_back(sd.name + ": " + r.message);
    }
  }
  return rep;
}

string Library::exportDisksTxt() const {
  string o =
      "# Collections exported from the Retro Amiga Drive's library.\n"
      "# name,disk1[,disk2...]     up to 10 disks, numbered 1..N; prefix ! = read-only\n"
      "# path = /images/<file> (the drive's storage), sd:/<path> (SD card),\n"
      "#        builtin:<name> or embedded:<name> (in the firmware)\n";
  for (const Collection *c : collections()) {
    string line = S(c->name);
    int n = 0;
    for (const Str &id : c->disks) {
      const Disk *d = disk(id);
      if (!d || !d->trashed.empty()) continue;
      line += ',';
      if (d->readOnly && !d->system) line += '!';
      line += S(d->path);
      n++;
    }
    if (n) o += line + "\n";
    else o += "# " + S(c->name) + ": no disks outside the Trashcan\n";
  }
  return o;
}

}  // namespace library
