// AmigaDb.cpp - see AmigaDb.h. The byte layout is in docs/DESIGN.md ("Catalogue").
#include "AmigaDb.h"

#include <string.h>

#include "AdfFormat.h"

namespace amigadb {

namespace {

enum : uint32_t {
  S_RECORDS = 1, S_NAMES, S_KEYS, S_PUBLISHERS, S_DISKS, S_CRC_INDEX, S_NAME_INDEX, S_IDS, S_ID_INDEX,
  S_IMAGES_IDX, S_IMAGES, S_URLS
};

const char *const TYPES[] = {"Application", "Game", "Demo", "Educational", "CoverDisk", "System", "Other"};
const char *const REGION_CODES[] = {"", "EU", "WW", "NA", "UK", "DE", "FR", "US",
                                    "ES", "IT", "AU", "SE", "OC", "FI", "NO", "BR"};
const char *const REGION_NAMES[] = {"No region recorded", "Europe", "World", "North America", "United Kingdom",
                                    "Germany", "France", "United States", "Spain", "Italy", "Australia",
                                    "Sweden", "Oceania", "Finland", "Norway", "Brazil"};
const char *const KINDS[] = {"Logo", "Disc", "Fanart", "Screenshot"};

inline bool isWord(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

// Byte-wise compare of a NUL-terminated key with the folded query: <0, 0 (equal), >0; *prefix
// is set when the key starts with the query.
int cmpKey(const char *key, const char *q, size_t qn, bool *prefix) {
  size_t i = 0;
  for (; i < qn; i++) {
    unsigned char a = (unsigned char)key[i], b = (unsigned char)q[i];
    if (a != b) {
      *prefix = false;
      return a < b ? -1 : 1;  // a NUL key end sorts first
    }
  }
  *prefix = true;
  return key[i] ? 1 : 0;
}

// Keeps the `max` smallest (by key, then record) of a stream of records, sorted.
struct Best {
  uint16_t rec[MAX_SEARCH];
  const char *key[MAX_SEARCH];
  size_t n = 0, max = 0;
  static bool less(const char *ka, uint16_t ra, const char *kb, uint16_t rb) {
    int c = strcmp(ka, kb);
    return c < 0 || (c == 0 && ra < rb);
  }
  void add(uint16_t r, const char *k) {
    if (max == 0) return;
    if (n == max && !less(k, r, key[n - 1], rec[n - 1])) return;
    size_t i = n < max ? n++ : n - 1;
    while (i > 0 && less(k, r, key[i - 1], rec[i - 1])) {
      rec[i] = rec[i - 1];
      key[i] = key[i - 1];
      i--;
    }
    rec[i] = r;
    key[i] = k;
  }
};

}  // namespace

const char *statusName(Status s) {
  switch (s) {
    case Status::Ok: return "ok";
    case Status::TooSmall: return "too small";
    case Status::BadMagic: return "bad magic";
    case Status::BadVersion: return "unsupported version";
    case Status::BadSize: return "wrong size";
    case Status::BadSections: return "bad section table";
    case Status::BadCrc: return "bad CRC";
  }
  return "?";
}

uint16_t Db::u16(size_t off) const {
  uint16_t v = 0;
  if (off + 2 <= len_) memcpy(&v, base_ + off, 2);
  return v;
}

uint32_t Db::u32(size_t off) const {
  uint32_t v = 0;
  if (off + 4 <= len_) memcpy(&v, base_ + off, 4);
  return v;
}

const char *Db::str(const Sec &s, uint32_t off) const {
  // Each string section ends with a NUL (checked in open), so a string starting inside it ends inside it.
  if (!base_ || off < s.off || off >= s.off + s.len) return nullptr;
  return (const char *)base_ + off;
}

Status Db::open(const uint8_t *base, size_t len) {
  base_ = nullptr;
  keysCopy_ = nullptr;
  len_ = 0;
  if (!base || len < HEADER_SIZE) return Status::TooSmall;
  if (memcmp(base, "AMDB", 4) != 0) return Status::BadMagic;
  uint16_t ver;
  memcpy(&ver, base + 4, 2);
  if (ver != VERSION) return Status::BadVersion;
  uint32_t h[10];
  memcpy(h, base + 8, sizeof h);  // size, crc, records, disks, images, publishers, date, sections
  uint32_t size = h[0], nsec = h[7];
  if (size > len || size < HEADER_SIZE) return Status::BadSize;
  if (nsec < 12 || nsec > 64 || HEADER_SIZE + 12ull * nsec > size) return Status::BadSections;

  Sec *slots[13] = {nullptr, &records_, &names_, &keys_, &pubs_, &disks_, &crcIdx_, &nameIdx_,
                    &ids_, &idIdx_, &imgIdx_, &imgs_, &urls_};
  bool seen[13] = {};
  for (uint32_t i = 0; i < nsec; i++) {
    uint32_t e[3];
    memcpy(e, base + HEADER_SIZE + 12 * i, 12);
    if (e[1] % 4 || e[1] < HEADER_SIZE + 12 * nsec || (uint64_t)e[1] + e[2] > size) return Status::BadSections;
    if (e[0] >= 1 && e[0] <= 12) {  // later formats may add sections: ignored
      if (seen[e[0]]) return Status::BadSections;
      seen[e[0]] = true;
      slots[e[0]]->off = e[1];
      slots[e[0]]->len = e[2];
    }
  }
  for (int i = 1; i <= 12; i++)
    if (!seen[i]) return Status::BadSections;

  uint32_t n = h[2], nd = h[3], ni = h[4], np = h[5];
  if (n == 0 || n > 65535) return Status::BadSections;
  if (records_.len != 20ull * n || disks_.len != 8ull * nd || crcIdx_.len != 8ull * nd ||
      nameIdx_.len < 2ull * n || idIdx_.len < 2ull * n || ids_.len <= 4ull * n ||
      pubs_.len < 4ull * (np + 1) || imgs_.len != 20ull * ni || imgIdx_.len % 8)
    return Status::BadSections;
  // String sections end with a NUL.
  const Sec *strs[] = {&names_, &keys_, &pubs_, &ids_, &urls_};
  for (const Sec *s : strs)
    if (s->len && base[s->off + s->len - 1] != 0) return Status::BadSections;
  if (names_.len == 0 || keys_.len == 0) return Status::BadSections;

  base_ = base;
  len_ = size;
  size_ = size;
  crc_ = h[1];
  nrec_ = n;
  ndisk_ = nd;
  nimg_ = ni;
  npub_ = np;
  date_ = h[6];
  nimgIdx_ = imgIdx_.len / 8;
  nurl_ = 0;
  if (urls_.len) {
    // Entries first, then their strings: the first entry's string starts right after the entries.
    uint32_t first = u32(urls_.off + 4);
    if (first < urls_.off || (first - urls_.off) % 8 || first - urls_.off > urls_.len) {
      base_ = nullptr;
      return Status::BadSections;
    }
    nurl_ = (first - urls_.off) / 8;
  }
  // The keys are stored in record order, one after another (search() walks them that way).
  if (u32(records_.off + 4) != keys_.off) {
    base_ = nullptr;
    return Status::BadSections;
  }
  return Status::Ok;
}

Status Db::verifyCrc() const {
  if (!base_) return Status::TooSmall;
  return adffmt::crc32(base_ + HEADER_SIZE, size_ - HEADER_SIZE) == crc_ ? Status::Ok : Status::BadCrc;
}

bool Db::rec20(uint16_t rec, uint32_t &nameOff, uint32_t &keyOff, uint16_t &pub, uint16_t &year, uint8_t &type,
               uint8_t &discs, uint32_t &discStart) const {
  if (!base_ || rec >= nrec_) return false;
  uint8_t r[20];
  memcpy(r, base_ + records_.off + 20u * rec, 20);
  memcpy(&nameOff, r, 4);
  memcpy(&keyOff, r + 4, 4);
  memcpy(&pub, r + 8, 2);
  memcpy(&year, r + 10, 2);
  type = r[12];
  discs = r[13];
  memcpy(&discStart, r + 16, 4);
  return true;
}

const char *Db::keyAt(uint16_t rec) const {
  uint32_t no, ko, ds;
  uint16_t p, y;
  uint8_t t, dc;
  if (!rec20(rec, no, ko, p, y, t, dc, ds)) return nullptr;
  const char *k = str(keys_, ko);
  return k && keysCopy_ ? keysCopy_ + (ko - keys_.off) : k;
}

const uint8_t *Db::keysSection(size_t *len) const {
  if (len) *len = base_ ? keys_.len : 0;
  return base_ ? base_ + keys_.off : nullptr;
}

const char *Db::key(uint16_t rec) const { return keyAt(rec); }

bool Db::get(uint16_t rec, Entry &out) const {
  uint32_t no, ko, ds;
  uint16_t pub, year;
  uint8_t type, dc;
  if (!rec20(rec, no, ko, pub, year, type, dc, ds)) return false;
  const char *name = str(names_, no);
  const char *id = str(ids_, u32(ids_.off + 4u * rec));
  if (!name || !id) return false;
  out.rec = rec;
  out.name = name;
  out.id = id;
  out.publisher = pub != 0xFFFF && pub < npub_ ? str(pubs_, u32(pubs_.off + 4u * pub)) : nullptr;
  out.year = year;
  out.type = type;
  out.discCount = dc;
  return true;
}

size_t Db::search(const char *query, uint16_t *recs, size_t max) const {
  if (!base_ || !query || !recs || max == 0) return 0;
  if (max > MAX_SEARCH) max = MAX_SEARCH;
  char q[MAX_QUERY + 1];
  size_t qn = fold(query, q, sizeof q);
  if (qn == 0) return 0;

  // Tier 1: names starting with the query, from the sorted name index.
  size_t lo = 0, hi = nrec_;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    const char *k = keyAt(u16(nameIdx_.off + 2 * mid));
    bool pre;
    if (k && cmpKey(k, q, qn, &pre) < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  size_t n = 0;
  for (size_t i = lo; i < nrec_ && n < max; i++) {
    uint16_t r = u16(nameIdx_.off + 2 * i);
    const char *k = keyAt(r);
    bool pre = false;
    if (!k) break;
    cmpKey(k, q, qn, &pre);
    if (!pre) break;
    recs[n++] = r;
  }
  if (qn == 1 || n == max) return n;

  // Tiers 2 and 3 in one pass over the keys (record order): a word starting with the query, then
  // the query anywhere. Keys starting with it are tier 1 already.
  Best t2, t3;
  t2.max = max - n;
  t3.max = max - n;
  const char *p = keysCopy_ ? keysCopy_ : (const char *)base_ + keys_.off;
  const char *end = p + keys_.len;
  // One pass over each key's bytes (the hot loop: ~740 KB): the query's bytes are never NUL, so
  // a compare that runs into the key's end stops there, and nothing reads past the section
  // (its last byte is a NUL, checked in open).
  const char q0 = q[0], *q1 = q + 1;
  const size_t qn1 = qn - 1;
  auto rest = [q1, qn1](const char *h) {  // h[1..] starts with q[1..]
    for (size_t i = 0; i < qn1; i++)
      if (h[1 + i] != q1[i]) return false;
    return true;
  };
  for (uint32_t r = 0; r < nrec_ && p < end; r++) {
    const char *k = p, *h = k;
    int tier = 0;
    if (*h == q0 && rest(h)) {
      tier = 1;  // a prefix: listed already
    } else if (*h) {
      for (h++; *h; h++) {
        if (*h != q0 || !rest(h)) continue;
        if (h[-1] == ' ') {
          tier = 2;
          break;
        }
        tier = 3;  // keep looking for a word start
      }
    }
    while (*h) h++;  // to the key's end (after a match)
    p = h + 1;
    if (tier == 2)
      t2.add((uint16_t)r, k);
    else if (tier == 3)
      t3.add((uint16_t)r, k);
  }
  for (size_t i = 0; i < t2.n && n < max; i++) recs[n++] = t2.rec[i];
  for (size_t i = 0; i < t3.n && n < max; i++) recs[n++] = t3.rec[i];
  return n;
}

size_t Db::lookupCrc(uint32_t crc, Hit *hits, size_t max) const {
  if (!base_ || !hits) return 0;
  size_t lo = 0, hi = ndisk_;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (u32(crcIdx_.off + 8 * mid) < crc)
      lo = mid + 1;
    else
      hi = mid;
  }
  size_t n = 0;
  for (size_t i = lo; i < ndisk_ && n < max && u32(crcIdx_.off + 8 * i) == crc; i++) {
    uint32_t di = u32(crcIdx_.off + 8 * i + 4);
    if (di >= ndisk_) continue;
    uint8_t e[8];
    memcpy(e, base_ + disks_.off + 8 * di, 8);
    uint16_t rec;
    memcpy(&rec, e + 4, 2);
    if (rec >= nrec_) continue;
    hits[n++] = {rec, e[6], e[7]};
  }
  return n;
}

size_t Db::disks(uint16_t rec, Disk *out, size_t max) const {
  uint32_t no, ko, ds;
  uint16_t p, y;
  uint8_t t, dc;
  if (!out || !rec20(rec, no, ko, p, y, t, dc, ds)) return 0;
  size_t n = 0;
  for (uint32_t i = 0; i < dc && n < max && ds + i < ndisk_; i++) {
    uint8_t e[8];
    memcpy(e, base_ + disks_.off + 8 * (ds + i), 8);
    memcpy(&out[n].crc, e, 4);
    out[n].disk = e[6];
    out[n].of = e[7];
    n++;
  }
  return n;
}

bool Db::findId(const char *id, uint16_t &rec) const {
  if (!base_ || !id) return false;
  size_t lo = 0, hi = nrec_;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    uint16_t r = u16(idIdx_.off + 2 * mid);
    const char *s = r < nrec_ ? str(ids_, u32(ids_.off + 4u * r)) : nullptr;
    if (!s) return false;
    int c = strcmp(s, id);
    if (c == 0) {
      rec = r;
      return true;
    }
    if (c < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  return false;
}

size_t Db::images(uint16_t rec, Image *out, size_t max) const {
  if (!base_ || !out || rec >= nrec_) return 0;
  size_t lo = 0, hi = nimgIdx_;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (u16(imgIdx_.off + 8 * mid) < rec)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo >= nimgIdx_ || u16(imgIdx_.off + 8 * lo) != rec) return 0;
  uint8_t count = base_[imgIdx_.off + 8 * lo + 2];
  uint32_t start = u32(imgIdx_.off + 8 * lo + 4);
  static const char HEX[] = "0123456789abcdef";
  size_t n = 0;
  for (uint32_t i = 0; i < count && n < max && start + i < nimg_; i++) {
    const uint8_t *e = base_ + imgs_.off + 20 * (start + i);
    uint8_t fl = e[16];
    Image &im = out[n++];
    im.kind = fl & 3;
    im.region = fl >> 4;
    char *w = im.file;
    if (fl & 4) {
      memcpy(w, "r2_", 3);
      w += 3;
    }
    for (int b = 0; b < 16; b++) {
      if (b == 4 || b == 6 || b == 8 || b == 10) *w++ = '-';
      *w++ = HEX[e[b] >> 4];
      *w++ = HEX[e[b] & 15];
    }
    memcpy(w, fl & 8 ? ".jpg" : ".png", 5);
  }
  return n;
}

const char *Db::url(uint16_t rec, char *buf, size_t len) const {
  if (!base_ || !buf || len == 0) return nullptr;
  size_t lo = 0, hi = nurl_;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (u16(urls_.off + 8 * mid) < rec)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo >= nurl_ || u16(urls_.off + 8 * lo) != rec) return nullptr;
  uint8_t fl = base_[urls_.off + 8 * lo + 2];
  const char *s = str(urls_, u32(urls_.off + 8 * lo + 4));
  if (!s) return nullptr;
  size_t pn = fl & 1 ? strlen(WIKI_PREFIX) : 0, sn = strlen(s);
  if (pn + sn + 1 > len) return nullptr;
  memcpy(buf, WIKI_PREFIX, pn);
  memcpy(buf + pn, s, sn + 1);
  return buf;
}

size_t fold(const char *in, char *out, size_t outLen) {
  if (!out || outLen == 0) return 0;
  size_t n = 0;
  bool gap = false;
  for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p; p++) {
    unsigned char c = *p;
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
    if (!isWord(c)) {
      gap = true;
      continue;
    }
    if (gap && n > 0) {
      if (n + 1 >= outLen) break;
      out[n++] = ' ';
    }
    gap = false;
    if (n + 1 >= outLen) break;
    out[n++] = (char)c;
  }
  if (n > 0 && out[n - 1] == ' ') n--;
  out[n] = 0;
  return n;
}

const char *typeName(uint8_t t) { return t < 7 ? TYPES[t] : "Unknown"; }
const char *regionCode(uint8_t r) { return r < 16 ? REGION_CODES[r] : ""; }
const char *regionName(uint8_t r) { return r < 16 ? REGION_NAMES[r] : ""; }
const char *imageKindName(uint8_t k) { return k < 4 ? KINDS[k] : ""; }

}  // namespace amigadb
