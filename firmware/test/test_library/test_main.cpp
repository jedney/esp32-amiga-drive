// Host unit tests for lib/Library: records, validation, the journal (replay, torn lines, the
// schema version, compaction), search, collections as disk sets, disks.txt import/export, the
// Trashcan, and a 3000-disk replay.
// Run:  pio test -e native
#include <unity.h>

#include <stdio.h>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "DiskName.h"
#include "DiskSet.h"
#include "Library.h"
#include "builtin_media.h"

using namespace library;

void setUp() {}
void tearDown() {}

namespace {

struct Sink : JournalSink {
  std::vector<std::string> lines;
  bool fail = false;
  bool append(const std::string &l) override {
    if (fail) return false;
    lines.push_back(l);
    return true;
  }
  std::string text() const {
    std::string t;
    for (const std::string &l : lines) t += l + "\n";
    return t;
  }
};

// Feeds text to replay() line by line, like the file reader on the drive.
std::function<bool(std::string &)> reader(const std::string &text) {
  auto pos = std::make_shared<size_t>(0);
  auto t = std::make_shared<std::string>(text);
  return [pos, t](std::string &line) {
    if (*pos >= t->size()) return false;
    size_t nl = t->find('\n', *pos);
    if (nl == std::string::npos) nl = t->size();
    line = t->substr(*pos, nl - *pos);
    *pos = nl + 1;
    return true;
  };
}

struct Fixture {
  Sink sink;
  Library lib;
  int tick = 0;
  Fixture() {
    lib.setSink(&sink);
    lib.setClock([this] {
      char b[32];
      snprintf(b, sizeof b, "2026-11-27T10:%02d:%02dZ", tick / 60 % 60, tick % 60);
      tick++;
      return std::string(b);
    });
  }
  std::string addDisk(const char *name, const char *path, bool ro = false) {
    Disk d;
    d.name = name;
    d.path = path;
    d.readOnly = ro;
    Result r = lib.putDisk(d);
    TEST_ASSERT_TRUE_MESSAGE(r.ok(), r.message.c_str());
    return r.id;
  }
  std::string addColl(const char *name, std::vector<std::string> disks) {
    Collection c;
    c.name = name;
    for (auto &d : disks) c.disks.emplace_back(d);
    Result r = lib.putCollection(c);
    TEST_ASSERT_TRUE_MESSAGE(r.ok(), r.message.c_str());
    return r.id;
  }
};



}  // namespace

// ---------------------------------------------------------------------------------------------

void test_create_and_update_disk() {
  Fixture f;
  const std::string id = f.addDisk("Lemmings", "/images/Lemmings.adf");
  TEST_ASSERT_EQUAL_STRING("d1", id.c_str());
  const Disk *d = f.lib.disk(id);
  TEST_ASSERT_NOT_NULL(d);
  TEST_ASSERT_EQUAL_STRING("2026-11-27T10:00:00Z", d->added.c_str());
  TEST_ASSERT_FALSE(d->system);
  TEST_ASSERT_EQUAL_UINT32(1, f.sink.lines.size());
  Disk e(*d);
  e.title = "Lemmings";
  e.crc32 = "1A2B3C4D";  // stored lower case
  TEST_ASSERT_TRUE(f.lib.putDisk(e).ok());
  d = f.lib.disk(id);
  TEST_ASSERT_EQUAL_STRING("1a2b3c4d", d->crc32.c_str());
  TEST_ASSERT_EQUAL_STRING("2026-11-27T10:00:00Z", d->added.c_str());  // kept
  TEST_ASSERT_EQUAL_STRING("2026-11-27T10:00:01Z", d->updated.c_str());
  TEST_ASSERT_EQUAL_UINT32(2, f.sink.lines.size());
  // System disks: read-only, their file can't change.
  const std::string s = f.addDisk("test_a", "builtin:test_a.adf");
  TEST_ASSERT_TRUE(f.lib.disk(s)->system && f.lib.disk(s)->readOnly);
  Disk x(*f.lib.disk(s));
  x.path = "/images/other.adf";
  TEST_ASSERT_TRUE(f.lib.putDisk(x).err == Err::System);
  // An unknown id is not a new disk.
  Disk y;
  y.id = "d99";
  y.name = "x";
  y.path = "/images/x.adf";
  TEST_ASSERT_TRUE(f.lib.putDisk(y).err == Err::NotFound);
}

void test_validation_messages() {
  Fixture f;
  Disk d;
  d.path = "/images/a.adf";
  Result r = f.lib.putDisk(d);
  TEST_ASSERT_TRUE(r.err == Err::Invalid);
  TEST_ASSERT_EQUAL_STRING("The disk's name can't be empty.", r.message.c_str());
  d.name = "a,b";
  TEST_ASSERT_EQUAL_STRING("The disk's name can't contain commas.", f.lib.putDisk(d).message.c_str());
  d.name = std::string(65, 'x').c_str();
  TEST_ASSERT_EQUAL_STRING("The disk's name can be at most 64 characters.", f.lib.putDisk(d).message.c_str());
  d.name = "\xC3\xA9";  // one character, two bytes: fine
  d.name.append(std::string(63, 'x').c_str());
  TEST_ASSERT_TRUE(f.lib.putDisk(d).ok());
  Disk p;
  p.name = "p";
  p.path = "images/a.adf";
  TEST_ASSERT_TRUE(f.lib.putDisk(p).message.find("must be in the drive's storage") != std::string::npos);
  p.path = "/images/a,b.adf";
  TEST_ASSERT_TRUE(f.lib.putDisk(p).message.find("commas") != std::string::npos);
  p.path = "/images/../x.adf";
  TEST_ASSERT_EQUAL_STRING("That isn't a valid file path.", f.lib.putDisk(p).message.c_str());
  p.path = "/images/a.adf";  // already used by the first disk
  r = f.lib.putDisk(p);
  TEST_ASSERT_TRUE(r.err == Err::Conflict);
  p.path = "sd:/amiga/images/a.adf";
  p.year = 1850;
  TEST_ASSERT_EQUAL_STRING("The year must be between 1970 and 2100.", f.lib.putDisk(p).message.c_str());
  p.year = 1991;
  TEST_ASSERT_TRUE(f.lib.putDisk(p).ok());
  // A refused write changes nothing in the journal.
  TEST_ASSERT_EQUAL_UINT32(2, f.sink.lines.size());
}

void test_collections_unique_names_and_limits() {
  Fixture f;
  std::vector<std::string> ids;
  for (int i = 0; i < 11; i++) ids.push_back(f.addDisk(("disk " + std::to_string(i)).c_str(), ("/images/" + std::to_string(i) + ".adf").c_str()));
  Collection c;
  c.name = "Big";
  for (auto &id : ids) c.disks.emplace_back(id);
  Result r = f.lib.putCollection(c);
  TEST_ASSERT_EQUAL_STRING("A collection holds 1 to 10 disks.", r.message.c_str());
  c.disks.pop_back();
  r = f.lib.putCollection(c);
  TEST_ASSERT_TRUE_MESSAGE(r.ok(), r.message.c_str());
  TEST_ASSERT_EQUAL_STRING("c1", r.id.c_str());
  Collection e;
  e.name = "big";  // case-insensitive clash
  e.disks.emplace_back(ids[0]);
  r = f.lib.putCollection(e);
  TEST_ASSERT_TRUE(r.err == Err::Conflict);
  TEST_ASSERT_EQUAL_STRING("There's already a collection called 'Big'.", r.message.c_str());
  e.name = "Other";
  e.disks.clear();
  TEST_ASSERT_EQUAL_STRING("A collection holds 1 to 10 disks.", f.lib.putCollection(e).message.c_str());
  e.disks.emplace_back("d77");
  TEST_ASSERT_EQUAL_STRING("There's no disk d77.", f.lib.putCollection(e).message.c_str());
  e.disks.clear();
  e.disks.emplace_back(ids[0]);
  e.cover = "d5";  // not one of its disks: dropped
  r = f.lib.putCollection(e);
  TEST_ASSERT_TRUE(r.ok());
  TEST_ASSERT_TRUE(f.lib.collection(r.id)->cover.empty());
  TEST_ASSERT_EQUAL_INT(1, f.lib.collection(r.id)->order);  // appended after Big
  // Renaming to the same name in another case is fine for itself.
  Collection b(*f.lib.collection("c1"));
  b.name = "BIG";
  TEST_ASSERT_TRUE(f.lib.putCollection(b).ok());
  TEST_ASSERT_NOT_NULL(f.lib.collectionByName("big"));
  TEST_ASSERT_EQUAL_UINT32(2, f.lib.collectionsUsing(ids[0]).size());  // Big and Other
  TEST_ASSERT_EQUAL_UINT32(1, f.lib.collectionsUsing(ids[1]).size());
}

void test_tags() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf"), b = f.addDisk("b", "/images/b.adf");
  const std::string c = f.addColl("two", {a, b});
  Tag t;
  t.uid = "e992b029";
  t.coll = c;
  t.disk = 2;
  Result r = f.lib.putTag(t);
  TEST_ASSERT_TRUE_MESSAGE(r.ok(), r.message.c_str());
  TEST_ASSERT_EQUAL_STRING("E992B029", r.id.c_str());
  t.disk = 3;
  TEST_ASSERT_TRUE(f.lib.putTag(t).message.find("it has 2 disks") != std::string::npos);
  t.disk = 1;
  t.uid = "04A1B2C3D4E580";  // 7 bytes
  TEST_ASSERT_TRUE(f.lib.putTag(t).ok());
  t.uid = "04A1B2C3D4E5";  // 6 bytes
  TEST_ASSERT_TRUE(f.lib.putTag(t).err == Err::Invalid);
  TEST_ASSERT_EQUAL_UINT32(2, f.lib.tagCount());
  // Purging the collection deletes its tags.
  TEST_ASSERT_TRUE(f.lib.purge(Kind::Collection, c).ok());
  TEST_ASSERT_EQUAL_UINT32(0, f.lib.tagCount());
}

void test_tag_validation_and_clamping() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf"), b = f.addDisk("b", "/images/b.adf"),
                    c3 = f.addDisk("c", "/images/c.adf");
  const std::string c = f.addColl("three", {a, b, c3});
  Tag t;
  t.uid = "E992B029";
  t.coll = c;
  t.disk = 3;
  t.nickname = "Three disk 3";
  TEST_ASSERT_TRUE(f.lib.putTag(t).ok());
  t.uid = "77CF858E";
  t.disk = 1;
  t.nickname = "";
  TEST_ASSERT_TRUE(f.lib.putTag(t).ok());
  // Validation: unknown collection, disk 0, a nickname over 40 characters.
  Tag bad(t);
  bad.coll = "c99";
  TEST_ASSERT_TRUE(f.lib.putTag(bad).err == Err::Invalid);
  bad = t;
  bad.disk = 0;
  TEST_ASSERT_TRUE(f.lib.putTag(bad).err == Err::Invalid);
  bad = t;
  bad.nickname = std::string(41, 'x');
  TEST_ASSERT_TRUE(f.lib.putTag(bad).err == Err::Invalid);
  bad.nickname = std::string(40, 'x');
  TEST_ASSERT_TRUE(f.lib.putTag(bad).ok());
  // A collection in the Trashcan can't get new tags.
  const std::string other = f.addColl("other", {a});
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Collection, other).ok());
  bad = t;
  bad.coll = other;
  TEST_ASSERT_TRUE(f.lib.putTag(bad).err == Err::Invalid);

  // The collection shrinks to 2 disks: the disk-3 tag moves to disk 2, with a note.
  Collection n(*f.lib.collection(c));
  n.disks.pop_back();
  Result r = f.lib.putCollection(n);
  TEST_ASSERT_TRUE_MESSAGE(r.ok(), r.message.c_str());
  TEST_ASSERT_EQUAL_UINT32(1, r.notes.size());
  TEST_ASSERT_TRUE(r.notes[0].find("E992B029") != std::string::npos);
  TEST_ASSERT_TRUE(r.notes[0].find("disk 2 of three (was disk 3)") != std::string::npos);
  TEST_ASSERT_EQUAL_INT(2, f.lib.tag("E992B029")->disk);
  TEST_ASSERT_EQUAL_INT(1, f.lib.tag("77CF858E")->disk);
  // A disk purged: the collection loses it, and the tag follows again.
  r = f.lib.purge(Kind::Disk, b);
  TEST_ASSERT_TRUE_MESSAGE(r.ok(), r.message.c_str());
  TEST_ASSERT_EQUAL_UINT32(1, r.notes.size());
  TEST_ASSERT_EQUAL_INT(1, f.lib.tag("E992B029")->disk);
  // The journal agrees: a replay gives the clamped disk.
  Library back;
  TEST_ASSERT_TRUE(back.replay(reader(f.sink.text())).ok);
  TEST_ASSERT_EQUAL_INT(1, back.tag("E992B029")->disk);
}

void test_touch_tag() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf");
  const std::string c = f.addColl("one", {a});
  Tag t;
  t.uid = "04A1B2C3D4E580";
  t.coll = c;
  TEST_ASSERT_TRUE(f.lib.putTag(t).ok());
  TEST_ASSERT_EQUAL_STRING("", f.lib.tag(t.uid)->lastSeen.c_str());
  const size_t lines = f.sink.lines.size();
  TEST_ASSERT_TRUE(f.lib.touchTag("04A1B2C3D4E580").ok());
  TEST_ASSERT_EQUAL_UINT32(lines + 1, f.sink.lines.size());
  TEST_ASSERT_TRUE(f.lib.tag(t.uid)->lastSeen.size() == 20);
  TEST_ASSERT_TRUE(f.lib.touchTag("00000000").err == Err::NotFound);
  f.lib.setClock([] { return std::string(); });  // no clock: nothing written
  TEST_ASSERT_TRUE(f.lib.touchTag("04A1B2C3D4E580").ok());
  TEST_ASSERT_EQUAL_UINT32(lines + 1, f.sink.lines.size());
}

void test_failed_write_changes_nothing() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf");
  f.sink.fail = true;
  Disk d(*f.lib.disk(a));
  d.name = "renamed";
  Result r = f.lib.putDisk(d);
  TEST_ASSERT_TRUE(r.err == Err::Storage);
  TEST_ASSERT_EQUAL_STRING("a", f.lib.disk(a)->name.c_str());
  Disk n;
  n.name = "new";
  n.path = "/images/new.adf";
  TEST_ASSERT_FALSE(f.lib.putDisk(n).ok());
  f.sink.fail = false;
  TEST_ASSERT_EQUAL_STRING("d2", f.lib.putDisk(n).id.c_str());  // the failed id isn't skipped
  f.lib.lock("The library was saved by newer firmware.");
  r = f.lib.putDisk(n);
  TEST_ASSERT_TRUE(r.err == Err::Locked);
  TEST_ASSERT_EQUAL_STRING("The library was saved by newer firmware.", r.message.c_str());
}

// ---------------------------------------------------------------------------------------------
// The journal

void test_replay_later_lines_win_and_ids_continue() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf");
  const std::string b = f.addDisk("b", "/images/b.adf");
  f.addColl("one", {a});
  Disk d(*f.lib.disk(a));
  d.name = "a2";
  f.lib.putDisk(d);
  TEST_ASSERT_TRUE(f.lib.purge(Kind::Disk, b).ok());
  Library r;
  ReplayReport rep = r.replay(reader(f.sink.text()));
  TEST_ASSERT_TRUE(rep.ok);
  TEST_ASSERT_EQUAL_UINT32(0, rep.skipped);
  TEST_ASSERT_EQUAL_STRING("a2", r.disk(a)->name.c_str());
  TEST_ASSERT_NULL(r.disk(b));
  TEST_ASSERT_EQUAL_UINT32(f.sink.text().size(), r.journalBytes());
  // Ids are never reused, even of a purged disk.
  Sink s2;
  r.setSink(&s2);
  Disk n;
  n.name = "c";
  n.path = "/images/c.adf";
  TEST_ASSERT_EQUAL_STRING("d3", r.putDisk(n).id.c_str());
}

void test_replay_skips_torn_last_line() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf");
  f.addDisk("b", "/images/b.adf");
  std::string text = f.sink.text();
  text += "{\"t\":\"disk\",\"id\":\"d3\",\"name\":\"to";  // power cut mid-line
  Library r;
  ReplayReport rep = r.replay(reader(text));
  TEST_ASSERT_TRUE(rep.ok);
  TEST_ASSERT_EQUAL_UINT32(1, rep.skipped);
  TEST_ASSERT_EQUAL_UINT32(3, rep.skippedLines[0]);
  TEST_ASSERT_EQUAL_UINT32(2, r.diskCount());
  // A broken line in the middle is skipped too; later lines still apply.
  std::string mid = f.sink.lines[0] + "\nnot json\n{\"t\":\"unknown\"}\n" + f.sink.lines[1] + "\n";
  rep = r.replay(reader(mid));
  TEST_ASSERT_EQUAL_UINT32(2, rep.skipped);
  TEST_ASSERT_EQUAL_UINT32(2, r.diskCount());
  TEST_ASSERT_NOT_NULL(r.disk(a));
}

void test_newer_schema_refused() {
  Library r;
  ReplayReport rep = r.replay(reader("{\"t\":\"meta\",\"v\":2,\"next\":{\"d\":5,\"c\":2}}\n"
                                      "{\"t\":\"disk\",\"id\":\"d1\",\"name\":\"a\",\"path\":\"/a.adf\"}\n"));
  TEST_ASSERT_FALSE(rep.ok);
  TEST_ASSERT_TRUE(rep.error.find("newer firmware") != std::string::npos);
  TEST_ASSERT_EQUAL_UINT32(0, r.diskCount());
}

void test_compaction_round_trip() {
  Fixture f;
  std::vector<std::string> ids;
  for (int i = 0; i < 5; i++) ids.push_back(f.addDisk(("d " + std::to_string(i)).c_str(), ("/images/" + std::to_string(i) + ".adf").c_str()));
  const std::string c1 = f.addColl("first", {ids[0], ids[1]});
  const std::string c2 = f.addColl("second", {ids[2]});
  for (int i = 0; i < 20; i++) {  // churn: the journal grows, the live data doesn't
    Collection c(*f.lib.collection(c1));
    c.notes = ("edit " + std::to_string(i)).c_str();
    f.lib.putCollection(c);
  }
  f.lib.trash(Kind::Collection, c2);
  f.lib.trash(Kind::Disk, ids[4]);
  f.lib.purge(Kind::Disk, ids[3]);
  Tag t;
  t.uid = "77CF858E";
  t.coll = c1;
  f.lib.putTag(t);
  TEST_ASSERT_TRUE(f.lib.journalBytes() > f.lib.liveBytes());

  std::string compacted;
  const size_t n = f.lib.compact([&](const std::string &l) { compacted += l + "\n"; });
  TEST_ASSERT_EQUAL_UINT32(compacted.size(), n);
  TEST_ASSERT_EQUAL_UINT32(f.lib.liveBytes(), n);
  TEST_ASSERT_EQUAL_STRING("{\"t\":\"meta\",\"v\":1,\"next\":{\"d\":6,\"c\":3}}", compacted.substr(0, compacted.find('\n')).c_str());

  Library r;
  r.replay(reader(compacted));
  std::string again;
  r.compact([&](const std::string &l) { again += l + "\n"; });
  TEST_ASSERT_EQUAL_STRING(compacted.c_str(), again.c_str());  // replay(compact(x)) == x
  TEST_ASSERT_EQUAL_STRING("edit 19", r.collection(c1)->notes.c_str());
  TEST_ASSERT_FALSE(r.collection(c2)->trashed.empty());  // trashed records are kept
  TEST_ASSERT_FALSE(r.disk(ids[4])->trashed.empty());
  TEST_ASSERT_NULL(r.disk(ids[3]));
  TEST_ASSERT_EQUAL_UINT32(1, r.tagCount());
  TEST_ASSERT_EQUAL_UINT32(n, r.liveBytes());
}

void test_should_compact() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf");
  TEST_ASSERT_FALSE(f.lib.shouldCompact());
  Disk d(*f.lib.disk(a));
  int i = 0;
  while (!f.lib.shouldCompact() && i < 1000) {
    d.notes = std::to_string(i++).c_str();
    f.lib.putDisk(d);
  }
  TEST_ASSERT_TRUE(f.lib.shouldCompact());
  TEST_ASSERT_TRUE(f.lib.journalBytes() > 2 * f.lib.liveBytes() + COMPACT_SLACK);
  f.lib.compacted(f.lib.liveBytes());
  TEST_ASSERT_FALSE(f.lib.shouldCompact());
}

// ---------------------------------------------------------------------------------------------
// Search and sets

void test_search_ranking_and_filters() {
  Fixture f;
  const std::string l1 = f.addDisk("Lemmings 2", "/images/l2.adf");
  const std::string l0 = f.addDisk("Lemmings", "/images/l1.adf");
  const std::string ol = f.addDisk("Oh No More Lemmings", "/images/ol.adf");
  const std::string dp = f.addDisk("Deluxe Paint", "sd:/amiga/images/dp.adf", true);
  const std::string sy = f.addDisk("test_a", "builtin:test_a.adf");
  Disk d(*f.lib.disk(dp));
  d.keywords.emplace_back("graphics");
  d.hd = true;
  f.lib.putDisk(d);
  f.addColl("Psygnosis classics", {l0, l1});

  std::vector<std::string> r = f.lib.search("lemmings");
  TEST_ASSERT_EQUAL_UINT32(3, r.size());
  TEST_ASSERT_EQUAL_STRING(l0.c_str(), r[0].c_str());  // the whole name
  TEST_ASSERT_EQUAL_STRING(l1.c_str(), r[1].c_str());  // starts with it
  TEST_ASSERT_EQUAL_STRING(ol.c_str(), r[2].c_str());  // contains it
  TEST_ASSERT_EQUAL_UINT32(2, f.lib.search("LEMM psyg").size());  // every word; collection names count
  TEST_ASSERT_EQUAL_UINT32(1, f.lib.search("graph").size());       // keywords
  TEST_ASSERT_EQUAL_STRING(ol.c_str(), f.lib.search("ol.adf")[0].c_str());  // the file name
  TEST_ASSERT_EQUAL_UINT32(0, f.lib.search("lemmings zzz").size());
  TEST_ASSERT_EQUAL_UINT32(5, f.lib.search("").size());

  Filter fl;
  fl.unassigned = true;
  TEST_ASSERT_EQUAL_UINT32(3, f.lib.search("", fl).size());
  fl = Filter();
  fl.location = Filter::Location::Sd;
  TEST_ASSERT_EQUAL_STRING(dp.c_str(), f.lib.search("", fl)[0].c_str());
  fl.location = Filter::Location::Program;
  TEST_ASSERT_EQUAL_STRING(sy.c_str(), f.lib.search("", fl)[0].c_str());
  fl = Filter();
  fl.readOnly = 1;
  TEST_ASSERT_EQUAL_UINT32(2, f.lib.search("", fl).size());  // read-only and system
  fl = Filter();
  fl.hd = 1;
  TEST_ASSERT_EQUAL_UINT32(1, f.lib.search("", fl).size());
  fl = Filter();
  fl.missing = 1;
  auto missing = [](const Disk &x) { return x.path == "/images/ol.adf"; };
  r = f.lib.search("", fl, missing);
  TEST_ASSERT_EQUAL_UINT32(1, r.size());
  TEST_ASSERT_EQUAL_STRING(ol.c_str(), r[0].c_str());
  // Trashed disks aren't found.
  f.lib.trash(Kind::Disk, ol);
  TEST_ASSERT_EQUAL_UINT32(2, f.lib.search("lemmings").size());
  // Collections: by name, title or disk names, in order.
  TEST_ASSERT_EQUAL_UINT32(1, f.lib.searchCollections("lemmings 2").size());
  TEST_ASSERT_EQUAL_UINT32(0, f.lib.searchCollections("paint").size());
}

void test_to_sets_order_ids_and_blocked() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf", true);
  const std::string b = f.addDisk("b", "/images/b.adf");
  const std::string s = f.addDisk("t", "builtin:test_a.adf");
  const std::string c1 = f.addColl("zeta", {a, b});
  const std::string c2 = f.addColl("alpha", {s});
  const std::string c3 = f.addColl("trashme", {b});
  Collection z(*f.lib.collection(c1));
  z.order = 5;  // after the others
  f.lib.putCollection(z);
  f.lib.trash(Kind::Collection, c3);
  diskset::ParseResult r = f.lib.toSets();
  TEST_ASSERT_EQUAL_UINT32(2, r.sets.size());
  TEST_ASSERT_EQUAL_STRING("alpha", r.sets[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING(c2.c_str(), r.sets[0].id.c_str());
  TEST_ASSERT_TRUE(r.sets[0].disks[0].readOnly);  // system disks are read-only
  TEST_ASSERT_EQUAL_STRING("zeta", r.sets[1].name.c_str());
  TEST_ASSERT_TRUE(r.sets[1].disks[0].readOnly);
  TEST_ASSERT_FALSE(r.sets[1].disks[1].readOnly);
  TEST_ASSERT_EQUAL_STRING("/images/b.adf", r.sets[1].disks[1].path.c_str());
  TEST_ASSERT_TRUE(r.sets[1].blocked.empty());
  TEST_ASSERT_EQUAL_INT(1, diskset::findSet(r, "ZETA"));
  // A disk in the Trashcan blocks its collections, which keep their disk numbers.
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Disk, b).ok());
  r = f.lib.toSets();
  TEST_ASSERT_EQUAL_UINT32(2, r.sets[1].disks.size());
  TEST_ASSERT_TRUE(r.sets[1].blocked.find("in the Trashcan") != std::string::npos);
  TEST_ASSERT_EQUAL_UINT32(1, r.warnings.size());
  // ...but editing that collection (e.g. renaming it) is still allowed while it keeps the disk.
  Collection zz(*f.lib.collection(c1));
  zz.name = "zeta2";
  TEST_ASSERT_TRUE(f.lib.putCollection(zz).ok());
  // Adding a trashed disk to another collection is refused.
  Collection n;
  n.name = "new";
  n.disks.emplace_back(b);
  TEST_ASSERT_TRUE(f.lib.putCollection(n).message.find("is in the Trashcan") != std::string::npos);
}

// ---------------------------------------------------------------------------------------------
// Trashcan

void test_trash_restore_purge() {
  Fixture f;
  const std::string a = f.addDisk("a", "/images/a.adf");
  const std::string b = f.addDisk("b", "/images/b.adf");
  const std::string s = f.addDisk("t", "builtin:test_a.adf");
  const std::string c = f.addColl("ab", {a, b});
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Disk, s).err == Err::System);
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Disk, a).ok());
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Disk, a).err == Err::Conflict);  // already there
  TEST_ASSERT_EQUAL_UINT32(1, f.lib.diskCount(true));
  TEST_ASSERT_NULL(f.lib.diskByPath("/images/a.adf"));
  TEST_ASSERT_EQUAL_UINT32(1, f.lib.collectionsUsing(a).size());  // still listed in its collection
  // Editing a trashed disk is refused.
  Disk e(*f.lib.disk(a));
  e.name = "x";
  TEST_ASSERT_TRUE(f.lib.putDisk(e).err == Err::Conflict);
  // Restore with a new file name (the old one was taken meanwhile).
  f.addDisk("a again", "/images/a.adf");
  TEST_ASSERT_TRUE(f.lib.restore(Kind::Disk, a).err == Err::Conflict);
  TEST_ASSERT_TRUE(f.lib.restore(Kind::Disk, a, "/images/a (restored).adf").ok());
  TEST_ASSERT_EQUAL_STRING("/images/a (restored).adf", f.lib.disk(a)->path.c_str());
  TEST_ASSERT_TRUE(f.lib.disk(a)->trashed.empty());
  // A collection restored under a name now taken gets a suffix.
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Collection, c).ok());
  f.addColl("AB", {b});
  TEST_ASSERT_TRUE(f.lib.restore(Kind::Collection, c).ok());
  TEST_ASSERT_EQUAL_STRING("ab (restored)", f.lib.collection(c)->name.c_str());
  // Purging a disk takes it out of every collection.
  TEST_ASSERT_TRUE(f.lib.purge(Kind::Disk, a).ok());
  TEST_ASSERT_EQUAL_UINT32(1, f.lib.collection(c)->disks.size());
  TEST_ASSERT_EQUAL_STRING(b.c_str(), f.lib.collection(c)->disks[0].c_str());
  TEST_ASSERT_TRUE(f.lib.purge(Kind::Disk, s).err == Err::System);
  TEST_ASSERT_TRUE(f.lib.purge(Kind::Disk, "d99").err == Err::NotFound);
  // Purge the only disk: the collection is left empty and blocked, not lost.
  TEST_ASSERT_TRUE(f.lib.purge(Kind::Disk, b).ok());
  TEST_ASSERT_EQUAL_UINT32(0, f.lib.collection(c)->disks.size());
  TEST_ASSERT_TRUE(f.lib.blockedReason(*f.lib.collection(c)).find("has no disks") != std::string::npos);
}

// ---------------------------------------------------------------------------------------------
// disks.txt

void test_import_export_round_trip() {
  Fixture f;
  ImportReport rep = f.lib.importDisksTxt(BUILTIN_DISKS_TXT);
  const diskset::ParseResult orig = diskset::parse(BUILTIN_DISKS_TXT);
  TEST_ASSERT_EQUAL_UINT32(0, rep.warnings.size());
  TEST_ASSERT_EQUAL_INT((int)orig.sets.size(), rep.collectionsAdded);
  // dp5.2_1..4, test_a..d (built in), /images/test_a, /images/test_b: one disk per path.
  TEST_ASSERT_EQUAL_INT(10, rep.disksAdded);
  const Disk *ta = f.lib.diskByPath("builtin:test_a.adf");
  TEST_ASSERT_NOT_NULL(ta);
  TEST_ASSERT_TRUE(ta->system);
  TEST_ASSERT_EQUAL_STRING("test_a", ta->name.c_str());
  TEST_ASSERT_EQUAL_UINT32(2, f.lib.collectionsUsing(ta->id).size());  // gamea and fourdisk

  const std::string out = f.lib.exportDisksTxt();
  const diskset::ParseResult back = diskset::parse(out.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, back.warnings.size());
  TEST_ASSERT_EQUAL_UINT32(orig.sets.size(), back.sets.size());
  for (size_t i = 0; i < orig.sets.size(); i++) {
    TEST_ASSERT_EQUAL_STRING(orig.sets[i].name.c_str(), back.sets[i].name.c_str());
    TEST_ASSERT_EQUAL_UINT32(orig.sets[i].disks.size(), back.sets[i].disks.size());
    for (size_t k = 0; k < orig.sets[i].disks.size(); k++)
      TEST_ASSERT_EQUAL_STRING(orig.sets[i].disks[k].path.c_str(), back.sets[i].disks[k].path.c_str());
  }
  // The same sets from the library as from the text, in order.
  const diskset::ParseResult sets = f.lib.toSets();
  TEST_ASSERT_EQUAL_UINT32(orig.sets.size(), sets.sets.size());
  TEST_ASSERT_EQUAL_STRING(orig.sets[0].name.c_str(), sets.sets[0].name.c_str());

  // Importing it again changes nothing; a changed set replaces that collection's disks.
  rep = f.lib.importDisksTxt(out.c_str());
  TEST_ASSERT_EQUAL_INT(0, rep.disksAdded + rep.collectionsAdded + rep.collectionsUpdated);
  TEST_ASSERT_EQUAL_INT((int)orig.sets.size(), rep.collectionsUnchanged);
  rep = f.lib.importDisksTxt("gamea,builtin:test_b.adf\nnewset,!/images/new.adf\nbad,name,/images/x.adf\n");
  TEST_ASSERT_EQUAL_INT(1, rep.collectionsUpdated);
  TEST_ASSERT_EQUAL_INT(2, rep.collectionsAdded);  // newset, and "bad" with /images/x.adf
  TEST_ASSERT_EQUAL_UINT32(1, rep.warnings.size());   // "name" isn't a path
  TEST_ASSERT_TRUE(f.lib.diskByPath("/images/new.adf")->readOnly);
  TEST_ASSERT_TRUE(f.lib.exportDisksTxt().find("newset,!/images/new.adf\n") != std::string::npos);
}

// ---------------------------------------------------------------------------------------------

void test_catalogue_links() {
  Fixture f;
  const std::string d1 = f.addDisk("DPaint 2", "/images/dp5.2_2.adf");
  Disk d = *f.lib.disk(d1);
  d.catalogue = "deluxe-paint-v-v5-2";
  d.catalogueDisk = 2;
  d.catalogueOf = 4;
  TEST_ASSERT_TRUE(f.lib.putDisk(d).ok());
  TEST_ASSERT_TRUE(f.sink.lines.back().find("\"catalogue\":{\"id\":\"deluxe-paint-v-v5-2\",\"disk\":2,\"of\":4}") !=
                   std::string::npos);
  // Validation: id length and control characters, disk 1-24, of 0-20.
  Disk bad = d;
  bad.catalogueDisk = 25;
  TEST_ASSERT_EQUAL(Err::Invalid, f.lib.putDisk(bad).err);
  bad = d;
  bad.catalogueDisk = 0;
  TEST_ASSERT_EQUAL(Err::Invalid, f.lib.putDisk(bad).err);
  bad = d;
  bad.catalogueOf = 21;
  TEST_ASSERT_EQUAL(Err::Invalid, f.lib.putDisk(bad).err);
  bad = d;
  bad.catalogue = std::string(129, 'x').c_str();
  TEST_ASSERT_EQUAL(Err::Invalid, f.lib.putDisk(bad).err);
  bad = d;
  bad.catalogue = "a	b";
  TEST_ASSERT_EQUAL(Err::Invalid, f.lib.putDisk(bad).err);
  // An all-digit id is kept as text.
  d.catalogue = "130819";
  d.catalogueDisk = 1;
  d.catalogueOf = 0;
  TEST_ASSERT_TRUE(f.lib.putDisk(d).ok());
  // Clearing: disk/of reset; catalogueNone kept until a link is set again.
  d.catalogue.clear();
  d.catalogueNone = true;
  TEST_ASSERT_TRUE(f.lib.putDisk(d).ok());
  TEST_ASSERT_EQUAL(0, f.lib.disk(d1)->catalogueDisk);
  TEST_ASSERT_TRUE(f.lib.disk(d1)->catalogueNone);
  TEST_ASSERT_TRUE(f.sink.lines.back().find("\"catalogueNone\":true") != std::string::npos);
  TEST_ASSERT_TRUE(f.sink.lines.back().find("\"catalogue\":") == std::string::npos);

  const std::string c1 = f.addColl("dpaint", {d1});
  Collection c = *f.lib.collection(c1);
  c.catalogueId = "deluxe-paint-v-v5-2";
  TEST_ASSERT_TRUE(f.lib.putCollection(c).ok());
  c.catalogueId = "x\ny";
  TEST_ASSERT_EQUAL(Err::Invalid, f.lib.putCollection(c).err);

  // Replay keeps them; a journal without them (older lines) gives none.
  Library again;
  ReplayReport rr = again.replay(reader(f.sink.text()));
  TEST_ASSERT_TRUE(rr.ok);
  TEST_ASSERT_TRUE(again.disk(d1)->catalogue.empty());
  TEST_ASSERT_TRUE(again.disk(d1)->catalogueNone);
  TEST_ASSERT_EQUAL_STRING("deluxe-paint-v-v5-2", again.collection(c1)->catalogueId.c_str());
  d = *again.disk(d1);
  Sink s2;
  again.setSink(&s2);
  d.catalogue = "deluxe-paint-v-v5-2";
  d.catalogueDisk = 2;
  d.catalogueOf = 4;
  TEST_ASSERT_TRUE(again.putDisk(d).ok());
  TEST_ASSERT_FALSE(again.disk(d1)->catalogueNone);  // a link replaces "none"
  Library third;
  std::string compacted;
  again.compact([&](const std::string &l) { compacted += l + "\n"; });
  TEST_ASSERT_TRUE(third.replay(reader(compacted)).ok);
  TEST_ASSERT_EQUAL_STRING("deluxe-paint-v-v5-2", third.disk(d1)->catalogue.c_str());
  TEST_ASSERT_EQUAL(2, third.disk(d1)->catalogueDisk);
  TEST_ASSERT_EQUAL(4, third.disk(d1)->catalogueOf);
  TEST_ASSERT_EQUAL_STRING("deluxe-paint-v-v5-2", third.collection(c1)->catalogueId.c_str());
}

void test_replay_3000_disks_quickly() {
  Fixture f;
  for (int i = 0; i < 3000; i++) {
    Disk d;
    d.name = ("Some Amiga Title (Disk " + std::to_string(i % 4 + 1) + " of 4)").c_str();
    d.path = ("sd:/amiga/images/title_" + std::to_string(i) + ".adf").c_str();
    d.crc32 = "1a2b3c4d";
    d.sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709";
    d.volume = "Volume";
    d.dos = "OFS";
    d.bytes = 901120;
    d.keywords.emplace_back("game");
    TEST_ASSERT_TRUE(f.lib.putDisk(d).ok());
  }
  for (int i = 0; i < 750; i++) {
    Collection c;
    c.name = ("Title " + std::to_string(i)).c_str();
    for (int k = 0; k < 4; k++) c.disks.emplace_back(("d" + std::to_string(i * 4 + k + 1)).c_str());
    TEST_ASSERT_TRUE(f.lib.putCollection(c).ok());
  }
  const std::string text = f.sink.text();
  Library r;
  const auto t0 = std::chrono::steady_clock::now();
  ReplayReport rep = r.replay(reader(text));
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  TEST_ASSERT_TRUE(rep.ok);
  TEST_ASSERT_EQUAL_UINT32(3750, rep.records);
  TEST_ASSERT_EQUAL_UINT32(3000, r.diskCount());
  char msg[64];
  snprintf(msg, sizeof msg, "replay of %u bytes took %.3f s", (unsigned)text.size(), s);
  TEST_MESSAGE(msg);
  TEST_ASSERT_TRUE_MESSAGE(s < 1.0, msg);
  const auto t1 = std::chrono::steady_clock::now();
  const size_t hits = r.search("disk 3").size();
  const double ss = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
  TEST_ASSERT_TRUE(hits >= 750);  // "Disk 3 of 4", and every disk of the collections named "Title ...3..."
  TEST_ASSERT_TRUE(ss < 1.0);
  TEST_ASSERT_EQUAL_UINT32(750, r.toSets().sets.size());
}

// Where files belong: images/<collection folder>/<file>; one collection per file disk.
void test_file_placement() {
  Fixture f;
  const std::string a = f.addDisk("a", "sd:/amiga/images/a.adf");
  const std::string b = f.addDisk("b", "/images/old/b.adf");
  const std::string loose = f.addDisk("loose", "sd:/amiga/images/deep/er/loose.adf");
  const std::string sys = f.addDisk("sys", "builtin:test_a.adf");
  const std::string c1 = f.addColl("Lemmings: Oh No", {a, b, sys});
  const std::string c2 = f.addColl("lemmings oh no", {a});  // the same folder name, case aside
  const std::string c3 = f.addColl("con", {b});
  auto folders = f.lib.folders();
  TEST_ASSERT_EQUAL_STRING("Lemmings Oh No", folders[c1].c_str());
  TEST_ASSERT_EQUAL_STRING(("lemmings oh no (" + c2 + ")").c_str(), folders[c2].c_str());
  TEST_ASSERT_EQUAL_STRING("con_", folders[c3].c_str());
  // The oldest collection is a disk's home; the others need copies.
  TEST_ASSERT_EQUAL_STRING(c1.c_str(), f.lib.homeOf(a)->id.c_str());
  TEST_ASSERT_NULL(f.lib.homeOf(sys));
  TEST_ASSERT_NULL(f.lib.homeOf(loose));
  auto place = [&](const std::string &id, const char *dir) { return f.lib.placeFor(*f.lib.disk(id), dir, folders); };
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/images/Lemmings Oh No/a.adf", place(a, "sd:/amiga/images").c_str());
  TEST_ASSERT_EQUAL_STRING("/images/Lemmings Oh No/b.adf", place(b, "/images").c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/images/loose.adf", place(loose, "sd:/amiga/images").c_str());
  TEST_ASSERT_EQUAL_STRING("", place(sys, "/images").c_str());
  auto shared = f.lib.sharedFileDisks();
  TEST_ASSERT_EQUAL(2, (int)shared.size());  // a in c2, b in c3 (the built-in disk is never copied)
  for (auto &p : shared) TEST_ASSERT_TRUE((p.first == c2 && p.second == a) || (p.first == c3 && p.second == b));
  // A collection in the Trashcan still holds its disks' files, after the live ones.
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Collection, c1).ok());
  TEST_ASSERT_EQUAL_STRING(c2.c_str(), f.lib.homeOf(a)->id.c_str());
  TEST_ASSERT_EQUAL_STRING(c3.c_str(), f.lib.homeOf(b)->id.c_str());
  folders = f.lib.folders();
  TEST_ASSERT_EQUAL_STRING("lemmings oh no", folders[c2].c_str());  // live collections choose first
  TEST_ASSERT_EQUAL_STRING(("Lemmings Oh No (" + c1 + ")").c_str(), folders[c1].c_str());
  TEST_ASSERT_TRUE(f.lib.purge(Kind::Collection, c2).ok());
  TEST_ASSERT_EQUAL_STRING(c1.c_str(), f.lib.homeOf(a)->id.c_str());  // only the trashed one holds it now
  TEST_ASSERT_EQUAL(0, (int)f.lib.sharedFileDisks().size());
}

// A collection's label: set only by setCollectionLabel, kept by edits, saved in the journal, and
// placed in <labels dir>/<folder>/<folder>-label.<ext> after a rename.
void test_collection_labels() {
  Fixture f;
  const std::string a = f.addDisk("a", "sd:/amiga/images/a.adf");
  const std::string c = f.addColl("Lemmings", {a});
  TEST_ASSERT_TRUE(f.lib.setCollectionLabel(c, "sd:/amiga/labels/Lemmings/Lemmings-label.jpg").ok());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/labels/Lemmings/Lemmings-label.jpg", f.lib.collection(c)->label.c_str());
  TEST_ASSERT_FALSE(f.lib.setCollectionLabel("c99", "/x.jpg").ok());
  TEST_ASSERT_FALSE(f.lib.setCollectionLabel(c, std::string("/bad\npath.jpg")).ok());
  // An edit (the Collections page sends no label) keeps it; so does one that sends another.
  Collection e(*f.lib.collection(c));
  e.name = "Lemmings 2";
  e.label = "";
  TEST_ASSERT_TRUE(f.lib.putCollection(e).ok());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/labels/Lemmings/Lemmings-label.jpg", f.lib.collection(c)->label.c_str());
  // Replayed from the journal.
  Library back;
  TEST_ASSERT_TRUE(back.replay(reader(f.sink.text())).ok);
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/labels/Lemmings/Lemmings-label.jpg", back.collection(c)->label.c_str());
  // Where it belongs now: the renamed collection's folder, keeping the extension.
  auto folders = f.lib.folders();
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/labels/Lemmings 2/Lemmings 2-label.jpg",
                           f.lib.labelPlaceFor(*f.lib.collection(c), "sd:/amiga/labels", folders).c_str());
  TEST_ASSERT_TRUE(f.lib.setCollectionLabel(c, "/labels/Lemmings 2/scan.PNG").ok());
  TEST_ASSERT_EQUAL_STRING("/labels/Lemmings 2/Lemmings 2-label.png",
                           f.lib.labelPlaceFor(*f.lib.collection(c), "/labels", folders).c_str());
  // In the Trashcan it can still be cleared; without a label there is nowhere to place.
  TEST_ASSERT_TRUE(f.lib.trash(Kind::Collection, c).ok());
  TEST_ASSERT_TRUE(f.lib.setCollectionLabel(c, "").ok());
  TEST_ASSERT_EQUAL_STRING("", f.lib.labelPlaceFor(*f.lib.collection(c), "/labels", f.lib.folders()).c_str());
}

// The file-name parser against the shared vectors (web/core/diskname.js passes the same ones:
// tools/check_web_logic.mjs).
void test_parse_disk_names() {
  FILE *f = fopen("test/test_library/disk_names.json", "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, "test/test_library/disk_names.json missing");
  std::string text;
  char buf[4096];
  for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
  fclose(f);
  JsonDocument doc;
  TEST_ASSERT_FALSE(deserializeJson(doc, text));
  int count = 0;
  for (JsonObject v : doc.as<JsonArray>()) {
    const char *name = v["name"];
    const NameParts p = parseDiskName(name);
    const std::string why = std::string("name '") + name + "' -> base '" + p.base + "' n " + std::to_string(p.n) + " of " +
                            std::to_string(p.of) + " year " + std::to_string(p.year) + " publisher '" + p.publisher + "'";
    TEST_ASSERT_EQUAL_STRING_MESSAGE(v["base"].as<const char *>(), p.base.c_str(), why.c_str());
    TEST_ASSERT_EQUAL_INT_MESSAGE(v["n"].as<int>(), p.n, why.c_str());
    TEST_ASSERT_EQUAL_INT_MESSAGE(v["of"].as<int>(), p.of, why.c_str());
    TEST_ASSERT_EQUAL_INT_MESSAGE(v["year"].as<int>(), p.year, why.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(v["publisher"].as<const char *>(), p.publisher.c_str(), why.c_str());
    count++;
  }
  TEST_ASSERT_TRUE(count >= 30);
}

// ------------------------------------------------------------------ merge (a backup added to what's here)
namespace {
std::string withCrc(Fixture &f, const char *name, const char *path, const char *crc) {
  const std::string id = f.addDisk(name, path);
  Disk d(*f.lib.disk(id));
  d.crc32 = crc;
  d.bytes = 901120;
  TEST_ASSERT_TRUE(f.lib.putDisk(d).ok());
  return id;
}
bool has(const std::vector<std::string> &v, const std::string &part) {
  for (const std::string &s : v)
    if (s.find(part) != std::string::npos) return true;
  return false;
}
}  // namespace

void test_merge_remaps_ids_and_names() {
  // The backup: d1, d2 in "Lemmings"; d3 alone; a tag on Lemmings disk 2; a label.
  Fixture b;
  const std::string b1 = withCrc(b, "Lemmings 1", "sd:/amiga/images/Lemmings/l1.adf", "11111111");
  const std::string b2 = withCrc(b, "Lemmings 2", "sd:/amiga/images/Lemmings/l2.adf", "22222222");
  withCrc(b, "Save disk", "/images/save.adf", "33333333");
  const std::string bc = b.addColl("Lemmings", {b1, b2});
  TEST_ASSERT_TRUE(b.lib.setCollectionLabel(bc, "sd:/amiga/labels/Lemmings/Lemmings-label.jpg").ok());
  Tag t;
  t.uid = "04A1B2C3D4E580";
  t.coll = bc;
  t.disk = 2;
  TEST_ASSERT_TRUE(b.lib.putTag(t).ok());

  // Here: different disks with the same ids, a collection called Lemmings with other disks, the
  // same label path, and a stray file where the save disk would go.
  Fixture h;
  const std::string h1 = withCrc(h, "Other 1", "/images/o1.adf", "44444444");
  withCrc(h, "Other 2", "sd:/amiga/images/Lemmings/l2.adf", "55555555");  // l2's path, other content
  const std::string hc = h.addColl("Lemmings", {h1});
  TEST_ASSERT_TRUE(h.lib.setCollectionLabel(hc, "sd:/amiga/labels/Lemmings/Lemmings-label.jpg").ok());
  const size_t disksBefore = h.lib.diskCount(), collsBefore = h.lib.collectionCount();

  MergeReport rep;
  const Result r = h.lib.merge(b.lib, &rep, [](const std::string &p) { return p == "/images/save.adf"; });
  TEST_ASSERT_TRUE_MESSAGE(r.ok(), r.message.c_str());
  TEST_ASSERT_EQUAL_INT(3, rep.disks);
  TEST_ASSERT_EQUAL_INT(1, rep.collections);
  TEST_ASSERT_EQUAL_INT(1, rep.tags);
  TEST_ASSERT_EQUAL_INT(0, rep.sameDisks);
  TEST_ASSERT_EQUAL_UINT32(disksBefore + 3, h.lib.diskCount());  // the counts add up
  TEST_ASSERT_EQUAL_UINT32(collsBefore + 1, h.lib.collectionCount());
  TEST_ASSERT_TRUE(has(rep.remapped, "disk d1 (Lemmings 1) is now d"));
  TEST_ASSERT_TRUE(has(rep.remapped, "disk d2 (Lemmings 2) is now d"));
  TEST_ASSERT_TRUE(has(rep.remapped, "collection c1"));
  // d3 was free here: kept.
  TEST_ASSERT_NOT_NULL(h.lib.disk("d3"));
  TEST_ASSERT_EQUAL_STRING("Save disk", h.lib.disk("d3")->name.c_str());
  // Paths taken (by a disk here, by a file) got " (restored)".
  TEST_ASSERT_EQUAL_STRING("/images/save (restored).adf", h.lib.disk("d3")->path.c_str());
  TEST_ASSERT_EQUAL_STRING("/images/save (restored).adf", rep.files["/images/save.adf"].c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/images/Lemmings/l2 (restored).adf",
                           rep.files["sd:/amiga/images/Lemmings/l2.adf"].c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/images/Lemmings/l1.adf", rep.files["sd:/amiga/images/Lemmings/l1.adf"].c_str());
  // The collection: renamed, its disks the new ids, its label renamed with its thumbnail.
  const Collection *nc = h.lib.collectionByName("Lemmings (2)");
  TEST_ASSERT_NOT_NULL(nc);
  TEST_ASSERT_EQUAL_UINT32(2, nc->disks.size());
  TEST_ASSERT_EQUAL_STRING("Lemmings 1", h.lib.disk(nc->disks[0])->name.c_str());
  TEST_ASSERT_EQUAL_STRING("Lemmings 2", h.lib.disk(nc->disks[1])->name.c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/labels/Lemmings/Lemmings-label (restored).jpg", nc->label.c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/labels/Lemmings/Lemmings-label (restored)-thumb.jpg",
                           rep.files["sd:/amiga/labels/Lemmings/Lemmings-thumb.jpg"].c_str());
  TEST_ASSERT_TRUE(nc->order > h.lib.collection(hc)->order);
  // The tag follows its collection.
  const Tag *nt = h.lib.tag("04A1B2C3D4E580");
  TEST_ASSERT_NOT_NULL(nt);
  TEST_ASSERT_EQUAL_STRING(nc->id.c_str(), nt->coll.c_str());
  TEST_ASSERT_EQUAL_INT(2, nt->disk);
  // A replay of the journal gives the same library.
  Library again;
  TEST_ASSERT_TRUE(again.replay(reader(h.sink.text())).ok);
  TEST_ASSERT_EQUAL_UINT32(h.lib.diskCount(), again.diskCount());
  TEST_ASSERT_NOT_NULL(again.collectionByName("Lemmings (2)"));
}

void test_merge_same_records_and_conflicting_tags() {
  Fixture b;
  const std::string b1 = withCrc(b, "Lemmings 1", "/images/l1.adf", "11111111");
  const std::string bc = b.addColl("Lemmings", {b1});
  Tag t;
  t.uid = "04A1B2C3";
  t.coll = bc;
  TEST_ASSERT_TRUE(b.lib.putTag(t).ok());
  // The same library here, plus the tag linked elsewhere.
  Fixture h;
  const std::string h1 = withCrc(h, "Lemmings 1", "/images/l1.adf", "11111111");
  h.addColl("Lemmings", {h1});
  const std::string h2 = withCrc(h, "Other", "/images/o.adf", "22222222");
  const std::string hc2 = h.addColl("Other", {h2});
  Tag ht;
  ht.uid = "04A1B2C3";
  ht.coll = hc2;
  TEST_ASSERT_TRUE(h.lib.putTag(ht).ok());
  const size_t lines = h.sink.lines.size();
  MergeReport rep;
  TEST_ASSERT_TRUE(h.lib.merge(b.lib, &rep).ok());
  TEST_ASSERT_EQUAL_INT(0, rep.disks);
  TEST_ASSERT_EQUAL_INT(1, rep.sameDisks);
  TEST_ASSERT_EQUAL_INT(1, rep.sameCollections);
  TEST_ASSERT_EQUAL_INT(0, rep.tags);
  TEST_ASSERT_TRUE(has(rep.skipped, "tag 04A1B2C3: it's linked to Other here"));
  TEST_ASSERT_EQUAL_STRING("", rep.files["/images/l1.adf"].c_str());  // the file is here already
  TEST_ASSERT_EQUAL_UINT32(lines, h.sink.lines.size());  // nothing written
  TEST_ASSERT_EQUAL_STRING(hc2.c_str(), h.lib.tag("04A1B2C3")->coll.c_str());
}

void test_merge_trash_and_system_disks() {
  Fixture b;
  const std::string sys = b.addDisk("Test A", "builtin:test_a.adf");
  const std::string tr = withCrc(b, "Old", "/images/old.adf", "77777777");
  TEST_ASSERT_TRUE(b.lib.trash(Kind::Disk, tr).ok());
  Fixture h;
  h.addDisk("Test A", "builtin:test_a.adf");          // d1 here too
  const std::string live = withCrc(h, "New", "/images/old.adf", "88888888");  // d2, the old path in use
  (void)live;
  MergeReport rep;
  auto fileOf = [](const Disk &d) {
    return d.trashed.empty() ? std::string(d.path.data(), d.path.size()) : "/trash/" + std::string(d.id.data(), d.id.size()) + "-old.adf";
  };
  TEST_ASSERT_TRUE(h.lib.merge(b.lib, &rep, {}, fileOf).ok());
  TEST_ASSERT_EQUAL_INT(1, rep.sameDisks);  // the system disk, by path
  TEST_ASSERT_EQUAL_INT(1, rep.disks);      // the trashed one, under a new id
  TEST_ASSERT_EQUAL_UINT32(1, h.lib.diskCount(true));
  const Disk *t = h.lib.disks(true)[0];
  TEST_ASSERT_EQUAL_STRING("/images/old.adf", t->path.c_str());  // kept: it isn't in use while trashed
  TEST_ASSERT_EQUAL_STRING(("/trash/" + std::string(t->id.c_str()) + "-old.adf").c_str(), rep.files["/trash/d2-old.adf"].c_str());
  TEST_ASSERT_FALSE(rep.files.count("builtin:test_a.adf"));
  (void)sys;
}

void test_merge_refused_while_locked() {
  Fixture b, h;
  b.addDisk("x", "/images/x.adf");
  h.lib.lock("restoring");
  MergeReport rep;
  TEST_ASSERT_FALSE(h.lib.merge(b.lib, &rep).ok());
  TEST_ASSERT_EQUAL_UINT32(0, h.lib.diskCount());
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_merge_remaps_ids_and_names);
  RUN_TEST(test_merge_same_records_and_conflicting_tags);
  RUN_TEST(test_merge_trash_and_system_disks);
  RUN_TEST(test_merge_refused_while_locked);
  RUN_TEST(test_create_and_update_disk);
  RUN_TEST(test_validation_messages);
  RUN_TEST(test_collections_unique_names_and_limits);
  RUN_TEST(test_tags);
  RUN_TEST(test_tag_validation_and_clamping);
  RUN_TEST(test_touch_tag);
  RUN_TEST(test_failed_write_changes_nothing);
  RUN_TEST(test_replay_later_lines_win_and_ids_continue);
  RUN_TEST(test_replay_skips_torn_last_line);
  RUN_TEST(test_newer_schema_refused);
  RUN_TEST(test_compaction_round_trip);
  RUN_TEST(test_should_compact);
  RUN_TEST(test_search_ranking_and_filters);
  RUN_TEST(test_to_sets_order_ids_and_blocked);
  RUN_TEST(test_trash_restore_purge);
  RUN_TEST(test_import_export_round_trip);
  RUN_TEST(test_replay_3000_disks_quickly);
  RUN_TEST(test_catalogue_links);
  RUN_TEST(test_parse_disk_names);
  RUN_TEST(test_file_placement);
  RUN_TEST(test_collection_labels);
  return UNITY_END();
}
