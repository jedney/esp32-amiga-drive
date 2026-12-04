// Library.h - the library: the user's disks, collections (the console's "disk sets") and RFID
// tags, held in memory and saved as an append-only journal of JSON lines (docs/DESIGN.md,
// "Collections and the library"). Plain C++17 + ArduinoJson, no ESP-IDF dependencies.
//
// Every change is validated, written as one journal line through a JournalSink and only then
// applied in memory, so memory and journal always agree. replay() rebuilds the library from the
// journal (a torn or malformed line is skipped and counted); compact() writes the current
// records as a fresh journal. Strings and containers use the std::pmr::memory_resource given
// to the constructor (PSRAM on the drive).
//
// Not thread-safe: the owner (main/library_store.cpp) serialises every call.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <map>
#include <memory_resource>
#include <string>
#include <string_view>
#include <vector>

#include "DiskSet.h"
#include "StoragePaths.h"

namespace library {

constexpr int SCHEMA = 1;          // the journal's "v"; a higher one is refused
constexpr size_t MAX_NAME = 64;    // disk and collection names (characters)
constexpr size_t MAX_TITLE = 128;  // titles, publisher (characters)
constexpr size_t MAX_NOTES = 2000;
constexpr size_t MAX_KEYWORDS = 20, MAX_KEYWORD = 32;
constexpr size_t MAX_PATH = 200;   // bytes
constexpr size_t MAX_NICKNAME = 40;
constexpr size_t MAX_CATALOGUE_ID = 128;  // bytes: a catalogue title's ID (lib/AmigaDb)
constexpr size_t COMPACT_SLACK = 16 * 1024;

using Str = std::pmr::string;
template <class T>
using Vec = std::pmr::vector<T>;
using Alloc = std::pmr::polymorphic_allocator<char>;

enum class Kind { Disk, Collection, Tag };
const char *kindName(Kind k);                    // "disk", "coll", "tag"
bool parseKind(std::string_view s, Kind *k);     // also accepts "collection"

// Records. Each is allocator-aware: in the library's containers its strings live in the
// library's memory resource; a copy made with the plain copy constructor uses the default heap.
struct Disk {
  using allocator_type = Alloc;
  explicit Disk(const allocator_type &a = {});
  Disk(const Disk &o, const allocator_type &a) : Disk(a) { *this = o; }
  Disk(Disk &&o, const allocator_type &a) : Disk(a) { *this = std::move(o); }
  Disk(const Disk &) = default;
  Disk(Disk &&) = default;
  Disk &operator=(const Disk &) = default;
  Disk &operator=(Disk &&) = default;

  Str id;          // "d42"
  Str name;        // shown in lists; 1-64 characters, no control characters or commas
  Str title;       // the software's title ("Deluxe Paint V"), optional
  Str notes;
  Vec<Str> keywords;
  Str path;        // "/images/x.adf", "sd:/...", "builtin:test_a.adf", "embedded:name"
  uint32_t bytes = 0;
  bool hd = false;
  Str crc32;       // 8 lower-case hex digits, "" until computed
  Str sha1;        // 40 lower-case hex digits, "" until computed
  Str volume;      // AmigaDOS volume name (UTF-8), "" for none
  Str dos;         // "OFS", "FFS-INTL", ... ; "" for a non-DOS disk or not yet read
  bool readOnly = false;
  bool system = false;  // a builtin:/embedded: image: always read-only, never deleted
  Str label;       // no longer used (labels are per collection); kept so older journals load
  Str publisher;
  int year = 0;    // 0 = unknown
  // The catalogue title and disk this file is: the title's ID ("" for none), disk 1-24 of 0-20
  // (0 = unknown). It records what the disk is, so it stays when the Amiga's writes change the
  // file. catalogueNone: the user cleared it, so the drive doesn't recognise the disk again.
  Str catalogue;
  int catalogueDisk = 0, catalogueOf = 0;
  bool catalogueNone = false;
  Str added, updated, trashed;  // ISO 8601 UTC, "" unknown; trashed "" = not in the Trashcan
};

struct Collection {
  using allocator_type = Alloc;
  explicit Collection(const allocator_type &a = {});
  Collection(const Collection &o, const allocator_type &a) : Collection(a) { *this = o; }
  Collection(Collection &&o, const allocator_type &a) : Collection(a) { *this = std::move(o); }
  Collection(const Collection &) = default;
  Collection(Collection &&) = default;
  Collection &operator=(const Collection &) = default;
  Collection &operator=(Collection &&) = default;

  Str id;          // "c7"
  Str name;        // unique (case-insensitive) among collections not in the Trashcan
  Str title, notes;
  Vec<Str> disks;  // disk ids, disk 1..N (1-10)
  Str cover;       // no longer used (labels replaced it); kept so older journals load
  // The label picture's path ("sd:/amiga/labels/<folder>/<folder>-label.jpg"), "" for none.
  // Changed only by setCollectionLabel(): putCollection() keeps it.
  Str label;
  int order = 0;   // position in the list; the first is the default at power-up
  Str catalogueId; // the catalogue title the collection holds, "" for none
  Str added, updated, lastInserted, trashed;
};

struct Tag {
  using allocator_type = Alloc;
  explicit Tag(const allocator_type &a = {});
  Tag(const Tag &o, const allocator_type &a) : Tag(a) { *this = o; }
  Tag(Tag &&o, const allocator_type &a) : Tag(a) { *this = std::move(o); }
  Tag(const Tag &) = default;
  Tag(Tag &&) = default;
  Tag &operator=(const Tag &) = default;
  Tag &operator=(Tag &&) = default;

  Str uid;         // hex, upper case: 8, 14 or 20 digits (4, 7 or 10 bytes)
  Str coll;        // collection id
  int disk = 1;    // 1-based
  Str nickname;
  Str lastSeen;
};

// Where journal lines go (a file on the drive, a string in the tests).
class JournalSink {
public:
  virtual bool append(const std::string &line) = 0;  // one line, without the newline
  virtual ~JournalSink() = default;
};

// InUse is the owner's: the disk is in the drive (the library itself doesn't know the drive).
enum class Err { None, Invalid, NotFound, Conflict, System, Storage, Locked, InUse };

struct Result {
  Err err = Err::None;
  std::string message;  // plain language, for the user
  std::string id;       // the record written (a new id for a new record)
  std::vector<std::string> notes;  // side effects worth a log line (tags moved to a collection's last disk)
  bool ok() const { return err == Err::None; }
  static Result fail(Err e, std::string m) { return {e, std::move(m), "", {}}; }
};

struct ReplayReport {
  bool ok = true;            // false: the journal was refused (error says why); the library is empty
  std::string error;
  size_t lines = 0, records = 0, skipped = 0;
  std::vector<size_t> skippedLines;  // 1-based, at most 20
  size_t bytes = 0;
};

struct ImportReport {
  int disksAdded = 0, collectionsAdded = 0, collectionsUpdated = 0, collectionsUnchanged = 0;
  std::vector<std::string> warnings;  // disks.txt parse warnings and refused entries
};

struct Filter {
  enum class Location { Any, Internal, Sd, Program } location = Location::Any;
  int hd = -1;              // -1 any, 0 DD only, 1 HD only
  int readOnly = -1;        // -1 any, 0 writable, 1 read-only (incl. system)
  int missing = -1;         // -1 any, 0 present, 1 missing (needs the callback)
  bool unassigned = false;  // only disks no collection uses
};

// "internal" ("/..."), "sd" ("sd:/..."), "program" (builtin:/embedded:).
const char *locationOf(std::string_view path);

// What Library::merge() did. Ids that were free here are kept; the rest are listed in remapped.
struct MergeReport {
  int disks = 0, collections = 0, tags = 0;  // added
  int sameDisks = 0, sameCollections = 0;    // already here: nothing added
  std::vector<std::string> remapped;         // plain language: "disk d3 (Lemmings 1) is now d14"
  std::vector<std::string> renamed;          // collections renamed, files given a new name
  std::vector<std::string> skipped;          // plain language: what wasn't added, and why
  // Each file of the other library (a disk's file, a label and its thumbnail) -> where it goes
  // here; "" when the same file is already here (nothing to write).
  std::map<std::string, std::string> files;
};

class Library {
public:
  explicit Library(std::pmr::memory_resource *mr = std::pmr::get_default_resource());

  // Where changes are written. Without a sink (or when locked) every write is refused.
  void setSink(JournalSink *s) { sink_ = s; }
  // "now" as ISO 8601 UTC, or "" while the clock isn't set.
  void setClock(std::function<std::string()> fn) { clock_ = std::move(fn); }
  // Refuses every write with this message (e.g. a journal from newer firmware). "" unlocks.
  void lock(const std::string &why) { locked_ = why; }
  const std::string &lockedWhy() const { return locked_; }

  // ------------------------------------------------------------ writes
  // A record with an empty id is new (an id is assigned); otherwise it replaces the record with
  // that id, which must exist. Timestamps are set here. Disks: path unique among disks not in
  // the Trashcan; system disks keep their path and stay read-only. Collections: 1-10 disks, each
  // known; disks newly added must not be in the Trashcan; the name unique.
  Result putDisk(const Disk &d);
  Result putCollection(const Collection &c);
  // Tags: the collection exists and isn't in the Trashcan, 1 <= disk <= its disk count, the
  // nickname at most 40 characters. When a collection loses disks (putCollection, or a disk
  // purged), its tags pointing past the end are moved to its last disk, with a note.
  Result putTag(const Tag &t);
  // Sets (or with "" clears) a collection's label picture path, also for one in the Trashcan
  // (one journal line). The path: at most MAX_PATH bytes, no control characters.
  Result setCollectionLabel(const std::string &id, const std::string &path);
  // Trashcan. trash() refuses system disks. restore() of a collection whose name is now taken
  // renames it "<name> (restored)". restore() of a disk takes the (possibly new) file path.
  Result trash(Kind k, const std::string &id);
  Result restore(Kind k, const std::string &id, const std::string &newPath = "");
  // Deletes the record. A purged disk is removed from every collection that used it, and a
  // purged collection's tags are deleted.
  Result purge(Kind k, const std::string &id);
  // Adds another library's records to this one (a backup restored with "add to what's here"):
  //   - a disk whose file path and CRC32 match a disk here is that disk (sameDisks); a system disk
  //     matches by path alone. Others are added, keeping their id if it's free here (else a new
  //     one); a path a disk here uses, or that fileTaken() says holds a file, gets " (restored)"
  //     before the extension (then " (restored) (2)", ...).
  //   - a collection with the same name and the same disks is that collection; another one called
  //     the same gets " (2)" (then " (3)", ...); its disks follow the disks' new ids; it goes
  //     after the collections here, in its own order. A label path that's taken is renamed too.
  //   - a tag whose UID is linked here already is skipped.
  // fileOf(d): where a disk's file is (a disk in the Trashcan keeps its file under its id
  // elsewhere); nullptr = its path. rep->files maps every file to its place here. Writes through
  // the sink; refused (nothing written) while locked.
  Result merge(const Library &other, MergeReport *rep,
               const std::function<bool(const std::string &path)> &fileTaken = {},
               const std::function<std::string(const Disk &d)> &fileOf = {});
  // Records the time a collection went into the drive (one journal line).
  Result touchInserted(const std::string &collId);
  // Records the time a tag was last on the reader (one journal line; nothing while the clock
  // isn't set). The caller limits how often (journal wear).
  Result touchTag(const std::string &uid);

  // ------------------------------------------------------------ reads (pointers stay valid until the next write)
  const Disk *disk(std::string_view id) const;
  const Collection *collection(std::string_view id) const;
  const Collection *collectionByName(std::string_view name) const;  // case-insensitive, not trashed
  const Tag *tag(std::string_view uid) const;
  const Disk *diskByPath(std::string_view path) const;  // not trashed
  std::vector<const Disk *> disks(bool trashed = false) const;           // by name
  std::vector<const Collection *> collections(bool trashed = false) const;  // by order, then name
  std::vector<const Tag *> tags() const;
  std::vector<const Collection *> collectionsUsing(std::string_view diskId) const;  // not trashed
  size_t diskCount(bool trashed = false) const;
  size_t collectionCount(bool trashed = false) const;
  size_t tagCount() const { return tags_.size(); }
  // Why a collection can't be inserted ("" if it can): a disk in the Trashcan or unknown, no disks.
  std::string blockedReason(const Collection &c) const;

  // Disks matching every word of `query` (case-insensitive) in the name, title, file name, volume,
  // keywords, notes, publisher or the names of collections that use them; ranked: the whole name, then names that
  // start with the query, then the rest; by name within each rank. An empty query matches all.
  std::vector<std::string> search(const std::string &query, const Filter &f = {},
                                  const std::function<bool(const Disk &)> &missing = {}) const;
  // Collections (not trashed) matching every word in the name, title, notes or disk names; by order.
  std::vector<std::string> searchCollections(const std::string &query) const;

  // ------------------------------------------------------------ journal
  // Rebuilds the library from journal lines (`next` returns false at the end). Clears it first.
  ReplayReport replay(const std::function<bool(std::string &line)> &next);
  // The current records as a fresh journal: the meta line first, then disks, collections, tags
  // (trashed ones included). Returns the bytes emitted (each line + 1 for its newline).
  size_t compact(const std::function<void(const std::string &line)> &emit) const;
  size_t journalBytes() const { return journalBytes_; }
  size_t liveBytes() const;  // what compact() would write
  bool shouldCompact() const { return journalBytes_ > 2 * liveBytes() + COMPACT_SLACK; }
  void compacted(size_t bytes) { journalBytes_ = bytes; }  // the journal was rewritten
  void clear();

  // ------------------------------------------------------------ disks.txt
  // Collections (not trashed, by order) as a diskset list: each SetDef carries the collection id,
  // the disks' paths and read-only flags (system disks are always read-only), and `blocked`
  // when it can't be inserted. Problems go into warnings.
  diskset::ParseResult toSets() const;
  // Imports a disks.txt: a disk per new path (system for builtin:/embedded:, read-only for '!'),
  // a collection per set, in file order. A set whose name exists replaces that collection's
  // disks. Writes through the sink as it goes.
  ImportReport importDisksTxt(const char *text);
  std::string exportDisksTxt() const;

  // ------------------------------------------------------------ where files belong
  // Image files live in <images dir>/<collection folder>/<file> (a disk in no collection: in the
  // images dir itself). A file disk belongs to one collection: the oldest (lowest id number) not
  // in the Trashcan that holds it, else the oldest in the Trashcan that does; nullptr for none.
  // System disks have no file: nullptr.
  const Collection *homeOf(std::string_view diskId) const;
  // Each collection's folder name (storepath::safeFolderName of its name, or its id if that
  // leaves nothing), unique case-insensitively: collections not in the Trashcan first, by id; a
  // name already taken gets " (<id>)". Collection id -> folder.
  std::map<std::string, std::string> folders() const;
  // Where a disk's file belongs: <imagesDir>/<home's folder>/<file name>, or <imagesDir>/<file
  // name> without a home. "" for system disks and disks in the Trashcan. imagesDir: the images
  // folder of the disk's volume ("/images", "sd:/amiga/images").
  std::string placeFor(const Disk &d, const std::string &imagesDir,
                       const std::map<std::string, std::string> &folders) const;
  // File disks that collections other than their home also hold (not in the Trashcan):
  // (collection id, disk id) per such membership. Each needs a copy of the file of its own.
  std::vector<std::pair<std::string, std::string>> sharedFileDisks() const;
  // Where a collection's label belongs: <labelsDir>/<folder>/<folder>-label<ext>, keeping the
  // label's extension (".jpg", ".png", ...). "" without a label. labelsDir: the labels folder of
  // the label's volume ("/labels", "sd:/amiga/labels").
  std::string labelPlaceFor(const Collection &c, const std::string &labelsDir,
                            const std::map<std::string, std::string> &folders) const;

  // Validation used by the writes, for callers that build names (e.g. from file names).
  static std::string checkName(std::string_view name, const char *what);  // "" if fine
  static std::string checkPath(std::string_view path);
  static std::string checkCatalogueId(std::string_view id);  // 1-128 bytes, no control characters
  static std::string cleanName(std::string_view raw);  // a valid name from a file name, "" if none

  std::pmr::memory_resource *resource() const { return mr_; }

private:
  struct Less {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const { return a < b; }
  };
  template <class T>
  using Map = std::pmr::map<Str, T, Less>;

  std::string now() const { return clock_ ? clock_() : std::string(); }
  std::string newId(char prefix);
  void noteId(std::string_view id);
  bool write(const std::string &line);
  Result writeFail() const;
  Result checkDisk(const Disk &d, const Disk *old) const;
  Result checkCollection(const Collection &c, const Collection *old) const;
  Result checkTag(const Tag &t) const;
  // Tags of the collection that point past its last disk now point at its last disk.
  bool clampTags(std::string_view collId, Result &r);
  std::string metaLine() const;
  bool applyRecord(const void *jsonObject, std::string *err);
  std::string uniqueCollectionName(std::string_view base, std::string_view exceptId) const;
  void storeDisk(const Disk &d);
  void storeCollection(const Collection &c);
  void storeTag(const Tag &t);
  void erase(Kind k, std::string_view id);
  void noteSize(const std::string &key, size_t bytes);  // 0 = the record is gone

  std::pmr::memory_resource *mr_;
  Map<Disk> disks_;
  Map<Collection> colls_;
  Map<Tag> tags_;
  Map<uint32_t> sizes_;  // each record's journal line length ("d:d4", "c:c2", "t:<uid>")
  size_t live_ = 0;      // their sum
  uint32_t nextDisk_ = 1, nextColl_ = 1;
  JournalSink *sink_ = nullptr;
  std::function<std::string()> clock_;
  std::string locked_;
  size_t journalBytes_ = 0;
};

// One record as a journal line, and back (exposed for the web API and the tests).
std::string diskLine(const Disk &d);
std::string collectionLine(const Collection &c);
std::string tagLine(const Tag &t);

// Case-insensitive (ASCII) equality.
bool iequals(std::string_view a, std::string_view b);

}  // namespace library
