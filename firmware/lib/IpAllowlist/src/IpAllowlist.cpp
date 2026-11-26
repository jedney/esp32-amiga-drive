// IpAllowlist.cpp - see IpAllowlist.h.
#include "IpAllowlist.h"

#include <stdio.h>

namespace ipallow {

namespace {

// Parses a decimal number of 1..maxDigits digits, no sign. Advances *p.
bool number(const char *&p, unsigned maxDigits, unsigned *v) {
  unsigned n = 0, digits = 0;
  while (*p >= '0' && *p <= '9') {
    if (++digits > maxDigits) return false;
    n = n * 10 + (unsigned)(*p++ - '0');
  }
  if (!digits) return false;
  *v = n;
  return true;
}

bool parseIpAt(const char *&p, uint32_t *ip) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    unsigned part;
    if (i && *p++ != '.') return false;
    if (!number(p, 3, &part) || part > 255) return false;
    v = v << 8 | part;
  }
  *ip = v;
  return true;
}

Entry make(uint32_t net, uint8_t bits) {
  Entry e;
  e.bits = bits;
  e.net = net & e.mask();
  return e;
}

}  // namespace

std::string Entry::str() const { return ipStr(net) + "/" + std::to_string(bits); }

bool parseIp(const std::string &text, uint32_t *ip) {
  const char *p = text.c_str();
  uint32_t v;
  if (!parseIpAt(p, &v) || *p) return false;
  *ip = v;
  return true;
}

std::string ipStr(uint32_t ip) {
  char b[16];
  snprintf(b, sizeof b, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 8 & 255),
           (unsigned)(ip & 255));
  return b;
}

bool parse(const std::string &text, Entry *e, std::string *err, bool *masked) {
  auto fail = [&](const std::string &why) {
    if (err) *err = "'" + text + "' isn't a valid range: " + why;
    return false;
  };
  const char *p = text.c_str();
  uint32_t ip;
  if (!parseIpAt(p, &ip)) return fail("use an address like 192.168.1.0/24 (four numbers 0-255, then /bits).");
  unsigned bits = 32;
  if (*p == '/') {
    p++;
    if (!number(p, 2, &bits) || *p || bits > 32) return fail("the number after / must be 0-32.");
  } else if (*p) {
    return fail("use an address like 192.168.1.0/24 (four numbers 0-255, then /bits).");
  }
  const Entry x = make(ip, (uint8_t)bits);
  if (masked) *masked = x.net != ip;
  if (e) *e = x;
  return true;
}

const Entry &apSubnet() {
  static const Entry e = make(0x01020300u, 24);  // 1.2.3.0/24
  return e;
}

const Entry &loopback() {
  static const Entry e = make(0x7F000000u, 8);  // 127.0.0.0/8
  return e;
}

bool contains(const std::vector<Entry> &list, uint32_t ip) {
  for (const Entry &e : list)
    if (e.contains(ip)) return true;
  return false;
}

bool alwaysAllowed(uint32_t ip) { return apSubnet().contains(ip) || loopback().contains(ip); }

bool Allowlist::set(const std::vector<std::string> &items, std::string *err) {
  std::vector<Entry> v;
  for (const std::string &s : items) {
    Entry e;
    if (!parse(s, &e, err)) return false;
    v.push_back(e);
  }
  list_ = v;
  return true;
}

std::vector<Entry> Allowlist::defaults() {
  return {make(0x0A000000u, 8), make(0xAC100000u, 12), make(0xC0A80000u, 16)};
}

std::vector<std::string> Allowlist::defaultStrings() {
  std::vector<std::string> v;
  for (const Entry &e : defaults()) v.push_back(e.str());
  return v;
}

bool wouldLockOut(const std::vector<Entry> &current, const std::vector<Entry> &proposed, uint32_t ip) {
  if (alwaysAllowed(ip)) return false;
  return contains(current, ip) && !contains(proposed, ip);
}

}  // namespace ipallow
