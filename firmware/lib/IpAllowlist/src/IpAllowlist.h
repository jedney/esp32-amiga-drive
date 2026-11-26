// IpAllowlist.h - which IPv4 addresses may open the admin web UI. Plain C++17.
//
// The editable list holds ranges ("a.b.c.d" or "a.b.c.d/n"). Two ranges are always allowed and
// are not part of it: the setup network's own subnet (1.2.3.0/24, so a phone joined to the
// drive's setup access point can never be locked out) and loopback (127.0.0.0/8). An empty
// editable list therefore means "only the setup network".
//
// Addresses are host-order uint32_t: 192.168.1.2 is 0xC0A80102.
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

namespace ipallow {

struct Entry {
  uint32_t net = 0;   // with the host bits cleared
  uint8_t bits = 32;  // prefix length, 0..32
  uint32_t mask() const { return bits == 0 ? 0 : 0xFFFFFFFFu << (32 - bits); }
  bool contains(uint32_t ip) const { return (ip & mask()) == net; }
  std::string str() const;  // "192.168.0.0/16"; a single address keeps "/32"
  bool operator==(const Entry &o) const { return net == o.net && bits == o.bits; }
};

// "192.168.1.2" -> 0xC0A80102. Strict: four decimal parts 0..255, no leading '+', no spaces.
bool parseIp(const std::string &text, uint32_t *ip);
std::string ipStr(uint32_t ip);

// Parses "a.b.c.d" (a /32) or "a.b.c.d/n". Host bits are cleared; *masked is set when that
// changed the address ("192.168.1.7/24" -> 192.168.1.0/24). On failure, *err is a plain-language
// message naming the text.
bool parse(const std::string &text, Entry *e, std::string *err = nullptr, bool *masked = nullptr);

// The setup network (always allowed) and loopback (always allowed).
const Entry &apSubnet();
const Entry &loopback();

// True if any entry contains ip.
bool contains(const std::vector<Entry> &list, uint32_t ip);
// True if ip is allowed whatever the editable list holds.
bool alwaysAllowed(uint32_t ip);

class Allowlist {
public:
  Allowlist() : list_(defaults()) {}
  void set(const std::vector<Entry> &list) { list_ = list; }
  // Parses each item; on the first bad one returns false with *err and leaves the list as it was.
  bool set(const std::vector<std::string> &items, std::string *err = nullptr);
  const std::vector<Entry> &entries() const { return list_; }
  bool allowed(uint32_t ip) const { return alwaysAllowed(ip) || contains(list_, ip); }

  // The RFC 1918 private ranges: 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16.
  static std::vector<Entry> defaults();
  static std::vector<std::string> defaultStrings();

private:
  std::vector<Entry> list_;
};

// True if replacing the editable list with `proposed` would stop `ip` (the client making the
// change) from reaching the admin page, when it can reach it now under `current`.
bool wouldLockOut(const std::vector<Entry> &current, const std::vector<Entry> &proposed, uint32_t ip);

}  // namespace ipallow
