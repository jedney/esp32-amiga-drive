// Tar.cpp - see Tar.h.
#include "Tar.h"

#include <stdlib.h>
#include <string.h>

namespace tar {

namespace {

constexpr size_t NAME = 100, PREFIX = 155, MAX_LONG = 4096, MAX_PAX = 64 * 1024;

// Field offsets in a ustar header.
enum : size_t {
  F_NAME = 0, F_MODE = 100, F_UID = 108, F_GID = 116, F_SIZE = 124, F_MTIME = 136, F_CHKSUM = 148,
  F_TYPE = 156, F_LINK = 157, F_MAGIC = 257, F_VERSION = 263, F_UNAME = 265, F_GNAME = 297, F_PREFIX = 345,
};

// An octal number in a field of `w` bytes: w-1 digits and a NUL.
void octal(uint8_t *f, size_t w, uint64_t v) {
  f[w - 1] = 0;
  for (size_t i = w - 1; i-- > 0;) {
    f[i] = (uint8_t)('0' + (v & 7));
    v >>= 3;
  }
}

// A number too big for octal (the size field holds 8 GiB - 1 in octal): GNU base-256.
void base256(uint8_t *f, size_t w, uint64_t v) {
  memset(f, 0, w);
  for (size_t i = w; i-- > 1;) {
    f[i] = (uint8_t)(v & 0xFF);
    v >>= 8;
  }
  f[0] = 0x80;
}

uint64_t number(const uint8_t *f, size_t w, bool *ok) {
  *ok = true;
  if (f[0] & 0x80) {  // base-256
    uint64_t v = f[0] & 0x3F;
    for (size_t i = 1; i < w; i++) {
      if (v >> 56) {
        *ok = false;
        return 0;
      }
      v = (v << 8) | f[i];
    }
    return v;
  }
  size_t i = 0;
  while (i < w && f[i] == ' ') i++;
  uint64_t v = 0;
  bool any = false;
  for (; i < w && f[i] >= '0' && f[i] <= '7'; i++) {
    v = (v << 3) | (uint64_t)(f[i] - '0');
    any = true;
  }
  for (; i < w; i++)
    if (f[i] != 0 && f[i] != ' ') *ok = false;
  if (!any) v = 0;
  return v;
}

std::string field(const uint8_t *f, size_t w) {
  size_t n = 0;
  while (n < w && f[n]) n++;
  return std::string((const char *)f, n);
}

void checksum(uint8_t *h) {
  memset(h + F_CHKSUM, ' ', 8);
  uint32_t sum = 0;
  for (size_t i = 0; i < BLOCK; i++) sum += h[i];
  octal(h + F_CHKSUM, 7, sum);  // six digits and a NUL, then the space already there
  h[F_CHKSUM + 7] = ' ';
}

bool zeroBlock(const uint8_t *b) {
  for (size_t i = 0; i < BLOCK; i++)
    if (b[i]) return false;
  return true;
}

uint64_t padOf(uint64_t size) { return (BLOCK - size % BLOCK) % BLOCK; }

}  // namespace

// ------------------------------------------------------------------ Writer
bool Writer::put(const void *p, size_t n) {
  if (failed_) return false;
  if (n && !sink_((const uint8_t *)p, n)) failed_ = true;
  out_ += failed_ ? 0 : n;
  return !failed_;
}

bool Writer::header(const std::string &name, uint64_t size, int64_t mtime, char type) {
  uint8_t h[BLOCK];
  memset(h, 0, sizeof h);
  // The name: as it is, or split into prefix '/' name, else the first 100 bytes (after an 'L' entry).
  if (name.size() <= NAME) {
    memcpy(h + F_NAME, name.data(), name.size());
  } else {
    size_t split = std::string::npos;
    for (size_t p = name.find('/'); p != std::string::npos; p = name.find('/', p + 1)) {
      if (p > PREFIX) break;
      const size_t rest = name.size() - p - 1;
      if (rest && rest <= NAME) {
        split = p;
        break;
      }
    }
    if (split != std::string::npos) {
      memcpy(h + F_PREFIX, name.data(), split);
      memcpy(h + F_NAME, name.data() + split + 1, name.size() - split - 1);
    } else {
      memcpy(h + F_NAME, name.data(), NAME);
    }
  }
  octal(h + F_MODE, 8, type == '5' ? 0755 : 0644);
  octal(h + F_UID, 8, 0);
  octal(h + F_GID, 8, 0);
  if (size < (1ULL << 33)) octal(h + F_SIZE, 12, size);
  else base256(h + F_SIZE, 12, size);
  octal(h + F_MTIME, 12, mtime > 0 ? (uint64_t)mtime : 0);
  h[F_TYPE] = (uint8_t)type;
  memcpy(h + F_MAGIC, "ustar", 6);  // with its NUL
  memcpy(h + F_VERSION, "00", 2);
  memcpy(h + F_UNAME, "root", 4);
  memcpy(h + F_GNAME, "root", 4);
  checksum(h);
  return put(h, sizeof h);
}

bool Writer::file(const std::string &name, uint64_t size, int64_t mtime) {
  if (failed_ || open_ || name.empty() || name.size() > MAX_LONG) return false;
  bool fits = name.size() <= NAME;
  if (!fits) {
    for (size_t p = name.find('/'); p != std::string::npos && p <= PREFIX; p = name.find('/', p + 1)) {
      const size_t rest = name.size() - p - 1;
      if (rest && rest <= NAME) {
        fits = true;
        break;
      }
    }
  }
  if (!fits) {  // a GNU long-name entry first: the whole name and a NUL
    const uint64_t n = name.size() + 1;
    if (!header("././@LongLink", n, 0, 'L') || !put(name.c_str(), (size_t)n)) return false;
    static const uint8_t zero[BLOCK] = {};
    if (!put(zero, (size_t)padOf(n))) return false;
  }
  const bool dir = name.back() == '/';
  if (!header(name, dir ? 0 : size, mtime, dir ? '5' : '0')) return false;
  size_ = left_ = dir ? 0 : size;
  open_ = true;
  return true;
}

bool Writer::data(const void *p, size_t n) {
  if (!open_ || n > left_) {
    failed_ = true;
    return false;
  }
  left_ -= n;
  return put(p, n);
}

bool Writer::end() {
  if (!open_ || left_) {
    failed_ = true;
    return false;
  }
  open_ = false;
  static const uint8_t zero[BLOCK] = {};
  return put(zero, (size_t)padOf(size_));
}

bool Writer::add(const std::string &name, const void *p, size_t n, int64_t mtime) {
  return file(name, n, mtime) && data(p, n) && end();
}

bool Writer::finish() {
  if (open_) return false;
  static const uint8_t zero[BLOCK] = {};
  return put(zero, BLOCK) && put(zero, BLOCK);
}

// ------------------------------------------------------------------ Reader
std::string Reader::checkName(const std::string &name) {
  if (name.empty()) return "An entry in the backup has no name.";
  for (unsigned char c : name)
    if (c < 0x20 || c == 0x7F) return "An entry in the backup has a name with control characters.";
  if (name[0] == '/' || name[0] == '\\' || (name.size() >= 2 && name[1] == ':'))
    return "The backup holds a file with an absolute path (" + name + "), so it was refused.";
  if (name.find('\\') != std::string::npos)
    return "The backup holds a file name with a backslash (" + name + "), so it was refused.";
  size_t a = 0;
  while (a <= name.size()) {
    size_t b = name.find('/', a);
    if (b == std::string::npos) b = name.size();
    if (name.compare(a, b - a, "..") == 0 && b - a == 2)
      return "The backup holds a file outside its own folders (" + name + "), so it was refused.";
    a = b + 1;
  }
  return "";
}

bool Reader::startEntry() {
  if (!h_.onEntry(cur_)) {
    fail("The backup was refused.");
    return false;
  }
  left_ = cur_.size;
  pad_ = padOf(cur_.size);
  if (!left_) {
    if (!h_.onEntryEnd()) {
      fail("The backup was refused.");
      return false;
    }
    st_ = State::Header;
    return true;
  }
  st_ = State::Data;
  return true;
}

// A whole header is in blk_.
bool Reader::header() {
  if (zeroBlock(blk_)) {
    if (++zeros_ == 2) {
      ended_ = true;
      st_ = State::End;
      h_.onEnd();
    }
    return true;
  }
  if (zeros_) {  // a single zero block inside the archive
    fail("The backup file is damaged: it has a gap in the middle.");
    return false;
  }
  bool ok;
  const uint64_t stored = number(blk_ + F_CHKSUM, 8, &ok);
  uint32_t usum = 0;
  int32_t ssum = 0;
  for (size_t i = 0; i < BLOCK; i++) {
    const uint8_t b = (i >= F_CHKSUM && i < F_CHKSUM + 8) ? ' ' : blk_[i];
    usum += b;
    ssum += (int8_t)b;
  }
  if (!ok || (stored != usum && (int64_t)stored != (int64_t)ssum)) {
    fail("The backup file is damaged (a header's checksum is wrong), so nothing was restored.");
    return false;
  }
  const uint64_t size = number(blk_ + F_SIZE, 12, &ok);
  if (!ok) {
    fail("The backup file is damaged (an entry's size can't be read).");
    return false;
  }
  char type = (char)blk_[F_TYPE];
  if (type == 0 || type == '7') type = '0';
  if (type == 'L' || type == 'x') {  // a long name (GNU) or pax attributes for the next entry
    if (size > (type == 'L' ? MAX_LONG : MAX_PAX)) {
      fail("The backup file is damaged (a file name is far too long).");
      return false;
    }
    meta_.clear();
    left_ = size;
    pad_ = padOf(size);
    st_ = type == 'L' ? State::Long : State::Pax;
    if (!left_) st_ = pad_ ? State::Pad : State::Header;
    return true;
  }
  if (type == 'K' || type == 'g') {  // a long link name, global pax attributes: not needed
    left_ = size;
    pad_ = padOf(size);
    st_ = left_ ? State::Skip : State::Header;
    return true;
  }
  std::string name;
  if (!longName_.empty()) {
    name.swap(longName_);
  } else {
    name = field(blk_ + F_NAME, NAME);
    if (memcmp(blk_ + F_MAGIC, "ustar", 6) == 0) {  // POSIX: the prefix field
      const std::string prefix = field(blk_ + F_PREFIX, PREFIX);
      if (!prefix.empty()) name = prefix + "/" + name;
    }
  }
  while (name.compare(0, 2, "./") == 0) name.erase(0, 2);
  if (type == '5' && !name.empty() && name.back() != '/') name += '/';
  const std::string why = checkName(name);
  if (!why.empty()) {
    fail(why);
    return false;
  }
  cur_ = Entry();
  cur_.name = name;
  cur_.size = size;
  cur_.mtime = (int64_t)number(blk_ + F_MTIME, 12, &ok);
  cur_.type = type;
  return startEntry();
}

bool Reader::feed(const uint8_t *p, size_t n) {
  if (failed()) return false;
  in_ += n;
  while (n) {
    switch (st_) {
      case State::End:
        return true;  // the record padding after the end blocks
      case State::Header: {
        const size_t k = n < BLOCK - have_ ? n : BLOCK - have_;
        memcpy(blk_ + have_, p, k);
        have_ += k;
        p += k;
        n -= k;
        if (have_ == BLOCK) {
          have_ = 0;
          if (!header()) return false;
        }
        break;
      }
      case State::Data: {
        const size_t k = (uint64_t)n < left_ ? n : (size_t)left_;
        if (!h_.onData(p, k)) {
          fail("The backup was refused.");
          return false;
        }
        left_ -= k;
        p += k;
        n -= k;
        if (!left_) {
          if (!h_.onEntryEnd()) {
            fail("The backup was refused.");
            return false;
          }
          st_ = pad_ ? State::Pad : State::Header;
        }
        break;
      }
      case State::Long:
      case State::Pax:
      case State::Skip: {
        const size_t k = (uint64_t)n < left_ ? n : (size_t)left_;
        if (st_ != State::Skip) meta_.append((const char *)p, k);
        left_ -= k;
        p += k;
        n -= k;
        if (!left_) {
          if (st_ == State::Long) {
            longName_ = meta_.substr(0, meta_.find('\0'));
          } else if (st_ == State::Pax) {
            // Records: "<len> <key>=<value>\n". Only "path" matters here.
            size_t at = 0;
            while (at < meta_.size()) {
              size_t sp = meta_.find(' ', at);
              if (sp == std::string::npos) break;
              const size_t len = (size_t)strtoul(meta_.c_str() + at, nullptr, 10);
              if (!len || at + len > meta_.size()) break;
              const std::string rec = meta_.substr(sp + 1, at + len - sp - 2);  // without the newline
              if (rec.compare(0, 5, "path=") == 0) longName_ = rec.substr(5);
              at += len;
            }
          }
          meta_.clear();
          st_ = pad_ ? State::Pad : State::Header;
        }
        break;
      }
      case State::Pad: {
        const size_t k = (uint64_t)n < pad_ ? n : (size_t)pad_;
        pad_ -= k;
        p += k;
        n -= k;
        if (!pad_) st_ = State::Header;
        break;
      }
    }
  }
  return true;
}

bool Reader::finish() {
  if (failed()) return false;
  if (ended_) return true;
  if (st_ == State::Header && have_ == 0 && longName_.empty()) {  // no end blocks, but nothing cut off
    h_.onEnd();
    ended_ = true;
    return true;
  }
  fail("The backup file ends early: it's incomplete, so nothing was restored.");
  return false;
}

}  // namespace tar
