// WebUtil.h - helpers for the admin web server: URL and query decoding, route matching, the
// Host/Origin guard (DNS rebinding and cross-site requests), ETags, and JSON text that is always
// valid UTF-8 (a browser closes a WebSocket on a text frame that isn't). Plain C++17, no
// ESP-IDF dependencies.
//
// Addresses are host-order uint32_t, as in IpAllowlist.h: 1.2.3.4 is 0x01020304.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>
#include <utility>
#include <vector>

namespace webutil {

// ------------------------------------------------------------------ URLs
// Decodes %XX escapes (and '+' as a space if plusIsSpace). Returns false on a bad escape
// ("%4", "%zz") or an encoded NUL; *out then holds what was decoded up to it.
bool urlDecode(const std::string &in, std::string *out, bool plusIsSpace = false);

// A parsed query string: "a=1&b=x%20y&flag".
struct Query {
  std::vector<std::pair<std::string, std::string>> items;  // decoded, in order
  bool has(const std::string &key) const;
  // The first value for key, or def. A key without '=' has the value "".
  std::string get(const std::string &key, const std::string &def = "") const;
  // The first value as a decimal integer; false (and *v unchanged) if absent or not a number.
  bool getInt(const std::string &key, long long *v) const;
};
// Pairs whose name or value has a bad escape are skipped. A leading '?' is ignored.
Query parseQuery(const std::string &query);

// Splits "/api/disks/d42" into decoded segments {"api", "disks", "d42"}. Empty segments ("//")
// are dropped. False if a segment has a bad escape or decodes to contain '/'.
bool splitPath(const std::string &path, std::vector<std::string> *segments);

// Matches a route pattern against a request path (without its query). Pattern segments:
//   literal   must equal the (decoded) path segment
//   *         any one segment, captured into *params
//   **        last only: the rest of the path (zero or more segments), captured as one
//             string joined with '/'
// "/api/disks/*" matches "/api/disks/d42" (params {"d42"}), not "/api/disks" or "/api/disks/a/b".
bool matchRoute(const std::string &pattern, const std::string &path, std::vector<std::string> *params = nullptr);

// ------------------------------------------------------------------ Host and Origin
// The names the drive answers to.
struct HostNames {
  uint32_t staIp = 0;   // the address on the user's network; 0 = none
  uint32_t apIp = 0;    // the setup network's address (1.2.3.4); 0 = none
  std::string host;     // the mDNS/DHCP name without ".local" ("amigadrive"); "" = none
};

// A Host header ("1.2.3.4", "amigadrive.local:80", "AmigaDrive.local.") names the drive: one of
// the two addresses, <host> or <host>.local, case-insensitive, an optional trailing dot and an
// optional numeric port. Empty, bracketed (IPv6) or otherwise malformed values are refused.
bool hostAllowed(const std::string &hostHeader, const HostNames &names);

struct Origin {
  std::string scheme;  // lower case: "http", "https"
  std::string host;    // lower case, no trailing dot
  int port = 0;        // the explicit port, or the scheme's default (80, 443)
};
// "http://1.2.3.4", "http://localhost:8080". No path, query, user info or IPv6. "null" and
// anything else malformed: false.
bool parseOrigin(const std::string &text, Origin *o);
// The same scheme, host and port (case and default ports normalised). Malformed: false.
bool sameOrigin(const std::string &a, const std::string &b);

// An Origin header is acceptable for a state-changing request or a WebSocket: an http origin
// whose host passes hostAllowed(), or exactly devOrigin (when not empty).
bool originAllowed(const std::string &origin, const HostNames &names, const std::string &devOrigin = "");

// ------------------------------------------------------------------ ETags
// "abc" -> "\"abc\"" (the header form).
std::string quoteEtag(const std::string &tag);
// If-None-Match ("\"abc\"", "W/\"abc\"", "\"x\", \"abc\"", "*") matches etag (unquoted).
bool etagMatches(const std::string &ifNoneMatch, const std::string &etag);

// ------------------------------------------------------------------ JSON text
// True if s is valid UTF-8 (no overlongs, surrogates or values past U+10FFFF).
bool utf8Valid(const char *s, size_t n);
// Replaces each invalid UTF-8 byte sequence with U+FFFD. Safe on serialised JSON: structural
// characters are ASCII, so only string contents change.
void sanitizeUtf8(std::string *s);
// Appends s as the body of a JSON string (no quotes): ", \ and control characters escaped,
// invalid UTF-8 replaced with U+FFFD.
void jsonEscape(std::string *out, const char *s, size_t n);

// ------------------------------------------------------------------ streaming base64
// Decodes standard base64 (RFC 4648 alphabet, '=' padding) fed in pieces of any size: a piece
// may end anywhere, even inside a quantum. Whitespace (space, tab, CR, LF) is skipped. Bytes go
// to the sink as they are decoded. After an invalid character, or data after the padding, it
// stops and error() is true.
class Base64Decoder {
public:
  using Sink = void (*)(void *ctx, const uint8_t *data, size_t n);
  Base64Decoder(Sink sink, void *ctx) : sink_(sink), ctx_(ctx) {}
  // False once an error was found.
  bool feed(const char *s, size_t n);
  // The input ended: true if it ended on a whole quantum (or was padded), with no error.
  bool finish();
  bool error() const { return err_; }
  uint64_t bytes() const { return out_; }  // decoded so far

private:
  void flush(size_t n);
  Sink sink_;
  void *ctx_;
  uint32_t acc_ = 0;
  int have_ = 0;  // sextets in acc_
  int pad_ = 0;   // '=' seen
  bool err_ = false;
  uint64_t out_ = 0;
  uint8_t buf_[192];
  size_t bn_ = 0;
};

// Finds the string value of a key in JSON text fed in pieces of any size and streams it out,
// unescaped (\" \\ \/ \n \r \t \b \f; \uXXXX gives '?'), without holding it: for a response
// whose value is megabytes long (an image in base64). Only keys outside strings count, at any
// depth; the first match wins. Everything else is skipped, so a malformed document just never
// matches.
class JsonStringStream {
public:
  using Sink = void (*)(void *ctx, const char *data, size_t n);
  JsonStringStream(const char *key, Sink sink, void *ctx) : key_(key), sink_(sink), ctx_(ctx) {}
  void feed(const char *s, size_t n);
  bool found() const { return state_ >= Value; }  // the value began
  bool complete() const { return state_ == Done; }  // its closing quote was seen

private:
  enum State { Outside, InString, AfterKey, BeforeValue, Value, Done };
  void emit(char c);
  void flushOut();
  std::string key_;
  Sink sink_;
  void *ctx_;
  State state_ = Outside;
  bool esc_ = false;
  int uni_ = 0;           // \uXXXX hex digits still to skip
  std::string cur_;       // the string being read (outside the value), up to key length + 1
  bool curOverflow_ = false;
  char out_[256];
  size_t on_ = 0;
};

}  // namespace webutil
