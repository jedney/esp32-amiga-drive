// Tar.h - a streaming tar writer and reader for the drive's backups (docs/DESIGN.md, "Backup and
// restore"). Plain C++17, no ESP-IDF dependencies (unit-tested on the PC).
//
// The writer makes POSIX ustar archives: a name longer than 100 bytes goes into the ustar prefix
// field (155 bytes) where a '/' splits it so, otherwise into a GNU long-name entry ("././@LongLink",
// type 'L'). Mode 0644, uid/gid 0, the header checksum computed. Python's tarfile, GNU tar,
// bsdtar and 7-Zip all read them.
//
// The reader is a push parser: feed() it pieces of any size (one byte at a time works) and it
// calls the handler for each entry. It checks every header's checksum, understands the ustar
// prefix, GNU long names and a pax header's "path", and refuses an entry whose name is absolute or
// has a ".." segment (path traversal), with a plain-language error.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>

namespace tar {

constexpr size_t BLOCK = 512;

class Writer {
public:
  // Receives the archive's bytes in order; returns false to stop (a write failed).
  using Sink = std::function<bool(const uint8_t *p, size_t n)>;
  explicit Writer(Sink sink) : sink_(std::move(sink)) {}

  // Starts an entry: its header (and a long-name entry first, if needed). Then exactly `size`
  // bytes through data(), then end(). False if the sink failed or the name can't be stored
  // (empty, or over 4 KB).
  bool file(const std::string &name, uint64_t size, int64_t mtime = 0);
  bool data(const void *p, size_t n);  // false if more than the entry's size or the sink failed
  bool end();                          // pads the entry to a whole block; false if data is short
  // A whole entry from memory.
  bool add(const std::string &name, const void *p, size_t n, int64_t mtime = 0);
  // The end of the archive: two zero blocks.
  bool finish();
  uint64_t bytes() const { return out_; }  // written so far

private:
  bool put(const void *p, size_t n);
  bool header(const std::string &name, uint64_t size, int64_t mtime, char type);
  Sink sink_;
  uint64_t left_ = 0, size_ = 0, out_ = 0;
  bool open_ = false, failed_ = false;
};

struct Entry {
  std::string name;   // the path inside the archive ("labels/sd/x/x-label.jpg"); a directory ends in '/'
  uint64_t size = 0;
  int64_t mtime = 0;
  char type = '0';    // '0' file, '5' directory, others as found ('1' hard link, '2' symlink, ...)
  bool isFile() const { return type == '0'; }
};

class Handler {
public:
  // Each returns false to stop the archive (Reader::error() is then the handler's `why`, if it
  // set one with Reader::fail(), else a generic message).
  virtual bool onEntry(const Entry &e) = 0;
  virtual bool onData(const uint8_t *p, size_t n) = 0;  // the entry's contents, in pieces
  virtual bool onEntryEnd() = 0;
  virtual void onEnd() {}                               // the end-of-archive blocks
  virtual ~Handler() = default;
};

class Reader {
public:
  explicit Reader(Handler &h) : h_(h) {}
  // Feeds the next bytes. False once the archive is refused (error() says why); after that it
  // takes nothing more. Bytes after the end-of-archive blocks are ignored.
  bool feed(const uint8_t *p, size_t n);
  // Call after the last byte: false (with error()) unless the archive ended properly (the end
  // blocks, or a clean end after the last entry's padding, as some writers leave out the end).
  bool finish();
  bool done() const { return ended_; }
  bool failed() const { return !error_.empty(); }
  const std::string &error() const { return error_; }
  void fail(const std::string &why) {
    if (error_.empty()) error_ = why;
  }
  uint64_t consumed() const { return in_; }  // bytes fed so far

  // "" if `name` may be written below a destination folder: not empty, not absolute ('/' or
  // '\\' first, or a drive letter "C:"), no ".." segment, no backslash, no control characters.
  static std::string checkName(const std::string &name);

private:
  enum class State { Header, Data, Pad, Long, Pax, Skip, End };
  bool header();
  bool startEntry();
  Handler &h_;
  State st_ = State::Header;
  uint8_t blk_[BLOCK];
  size_t have_ = 0;        // bytes in blk_ (headers)
  uint64_t left_ = 0;      // data bytes left in the current entry
  uint64_t pad_ = 0;       // padding bytes left
  std::string longName_;   // from a GNU 'L' entry or a pax "path", for the next entry
  std::string meta_;       // collecting an 'L' or pax entry's contents
  Entry cur_;
  int zeros_ = 0;
  bool ended_ = false;
  uint64_t in_ = 0;
  std::string error_;
};

}  // namespace tar
