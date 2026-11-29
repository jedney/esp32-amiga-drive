// WebUtil.cpp - see WebUtil.h.
#include "WebUtil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace webutil {

namespace {

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string lower(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return s;
}

bool allDigits(const std::string &s) {
  if (s.empty() || s.size() > 5) return false;
  for (char c : s)
    if (c < '0' || c > '9') return false;
  return true;
}

// Dotted quad -> host order. Strict: four parts 0..255, digits only.
bool parseIpv4(const std::string &s, uint32_t *ip) {
  uint32_t v = 0;
  int parts = 0;
  size_t i = 0;
  while (parts < 4) {
    size_t j = i;
    unsigned n = 0;
    while (j < s.size() && s[j] >= '0' && s[j] <= '9' && j - i < 3) n = n * 10 + (unsigned)(s[j++] - '0');
    if (j == i || n > 255) return false;
    v = v << 8 | n;
    parts++;
    if (parts < 4) {
      if (j >= s.size() || s[j] != '.') return false;
      j++;
    }
    i = j;
  }
  if (i != s.size()) return false;
  *ip = v;
  return true;
}

// Splits "host[:port]" (host lower-cased, trailing dot removed). False if malformed.
bool splitHostPort(const std::string &text, std::string *host, std::string *port) {
  if (text.empty() || text[0] == '[') return false;  // IPv6 literal: never ours
  const size_t colon = text.find(':');
  *host = lower(colon == std::string::npos ? text : text.substr(0, colon));
  *port = colon == std::string::npos ? "" : text.substr(colon + 1);
  if (colon != std::string::npos && !allDigits(*port)) return false;
  if (!host->empty() && host->back() == '.') host->pop_back();
  if (host->empty()) return false;
  for (char c : *host)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) return false;
  return true;
}

bool nameMatches(const std::string &host, const HostNames &n) {
  uint32_t ip;
  if (parseIpv4(host, &ip)) return ip && (ip == n.staIp || ip == n.apIp);
  if (n.host.empty()) return false;
  const std::string h = lower(n.host);
  return host == h || host == h + ".local";
}

// Length of the valid UTF-8 sequence at p (1..4), or 0 if it isn't one.
size_t utf8Seq(const unsigned char *p, size_t n) {
  const unsigned char c = p[0];
  if (c < 0x80) return 1;
  size_t len;
  uint32_t cp;
  if (c >= 0xC2 && c <= 0xDF) {
    len = 2;
    cp = c & 0x1F;
  } else if (c >= 0xE0 && c <= 0xEF) {
    len = 3;
    cp = c & 0x0F;
  } else if (c >= 0xF0 && c <= 0xF4) {
    len = 4;
    cp = c & 0x07;
  } else {
    return 0;  // continuation byte, overlong lead (C0, C1) or past U+10FFFF (F5..FF)
  }
  if (n < len) return 0;
  for (size_t i = 1; i < len; i++) {
    if ((p[i] & 0xC0) != 0x80) return 0;
    cp = cp << 6 | (p[i] & 0x3F);
  }
  if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return 0;  // overlong, surrogate
  if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
  return len;
}

const char REPLACEMENT[] = "\xEF\xBF\xBD";  // U+FFFD

}  // namespace

// ------------------------------------------------------------------ URLs
bool urlDecode(const std::string &in, std::string *out, bool plusIsSpace) {
  out->clear();
  out->reserve(in.size());
  for (size_t i = 0; i < in.size(); i++) {
    const char c = in[i];
    if (c == '%') {
      if (i + 2 >= in.size()) return false;
      const int h = hexVal(in[i + 1]), l = hexVal(in[i + 2]);
      if (h < 0 || l < 0) return false;
      const char v = (char)(h << 4 | l);
      if (v == '\0') return false;
      *out += v;
      i += 2;
    } else if (c == '+' && plusIsSpace) {
      *out += ' ';
    } else {
      *out += c;
    }
  }
  return true;
}

bool Query::has(const std::string &key) const {
  for (const auto &kv : items)
    if (kv.first == key) return true;
  return false;
}

std::string Query::get(const std::string &key, const std::string &def) const {
  for (const auto &kv : items)
    if (kv.first == key) return kv.second;
  return def;
}

bool Query::getInt(const std::string &key, long long *v) const {
  for (const auto &kv : items) {
    if (kv.first != key) continue;
    const std::string &s = kv.second;
    if (s.empty() || s.size() > 18) return false;
    size_t i = s[0] == '-' ? 1 : 0;
    if (i == s.size()) return false;
    for (size_t j = i; j < s.size(); j++)
      if (s[j] < '0' || s[j] > '9') return false;
    *v = strtoll(s.c_str(), nullptr, 10);
    return true;
  }
  return false;
}

Query parseQuery(const std::string &query) {
  Query q;
  size_t i = !query.empty() && query[0] == '?' ? 1 : 0;
  while (i <= query.size()) {
    size_t amp = query.find('&', i);
    if (amp == std::string::npos) amp = query.size();
    const std::string part = query.substr(i, amp - i);
    if (!part.empty()) {
      const size_t eq = part.find('=');
      std::string k, v;
      if (urlDecode(part.substr(0, eq), &k, true) &&
          (eq == std::string::npos || urlDecode(part.substr(eq + 1), &v, true)) && !k.empty())
        q.items.emplace_back(k, v);
    }
    i = amp + 1;
  }
  return q;
}

bool splitPath(const std::string &path, std::vector<std::string> *segments) {
  segments->clear();
  size_t i = 0;
  while (i < path.size()) {
    size_t slash = path.find('/', i);
    if (slash == std::string::npos) slash = path.size();
    if (slash > i) {
      std::string seg;
      if (!urlDecode(path.substr(i, slash - i), &seg) || seg.find('/') != std::string::npos) return false;
      segments->push_back(seg);
    }
    i = slash + 1;
  }
  return true;
}

bool matchRoute(const std::string &pattern, const std::string &path, std::vector<std::string> *params) {
  std::vector<std::string> pat, seg;
  if (!splitPath(pattern, &pat) || !splitPath(path, &seg)) return false;
  std::vector<std::string> got;
  size_t i = 0;
  for (; i < pat.size(); i++) {
    if (pat[i] == "**" && i + 1 == pat.size()) {
      std::string rest;
      for (size_t j = i; j < seg.size(); j++) rest += (j > i ? "/" : "") + seg[j];
      got.push_back(rest);
      if (params) *params = got;
      return true;
    }
    if (i >= seg.size()) return false;
    if (pat[i] == "*") got.push_back(seg[i]);
    else if (pat[i] != seg[i]) return false;
  }
  if (i != seg.size()) return false;
  if (params) *params = got;
  return true;
}

// ------------------------------------------------------------------ Host and Origin
bool hostAllowed(const std::string &hostHeader, const HostNames &names) {
  std::string host, port;
  if (!splitHostPort(hostHeader, &host, &port)) return false;
  return nameMatches(host, names);
}

bool parseOrigin(const std::string &text, Origin *o) {
  const size_t sep = text.find("://");
  if (sep == std::string::npos || sep == 0) return false;
  Origin r;
  r.scheme = lower(text.substr(0, sep));
  if (r.scheme != "http" && r.scheme != "https") return false;
  std::string rest = text.substr(sep + 3);
  if (rest.find_first_of("/?#@") != std::string::npos) return false;
  std::string port;
  if (!splitHostPort(rest, &r.host, &port)) return false;
  r.port = port.empty() ? (r.scheme == "https" ? 443 : 80) : atoi(port.c_str());
  if (r.port <= 0 || r.port > 65535) return false;
  *o = r;
  return true;
}

bool sameOrigin(const std::string &a, const std::string &b) {
  Origin x, y;
  return parseOrigin(a, &x) && parseOrigin(b, &y) && x.scheme == y.scheme && x.host == y.host && x.port == y.port;
}

bool originAllowed(const std::string &origin, const HostNames &names, const std::string &devOrigin) {
  Origin o;
  if (!parseOrigin(origin, &o)) return false;
  if (!devOrigin.empty() && sameOrigin(origin, devOrigin)) return true;
  return o.scheme == "http" && nameMatches(o.host, names);
}

// ------------------------------------------------------------------ ETags
std::string quoteEtag(const std::string &tag) { return "\"" + tag + "\""; }

bool etagMatches(const std::string &ifNoneMatch, const std::string &etag) {
  size_t i = 0;
  const std::string &s = ifNoneMatch;
  while (i < s.size()) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == ',')) i++;
    if (i >= s.size()) break;
    if (s[i] == '*') return true;
    if (s.compare(i, 2, "W/") == 0) i += 2;
    if (i < s.size() && s[i] == '"') {
      const size_t end = s.find('"', i + 1);
      if (end == std::string::npos) return false;
      if (s.compare(i + 1, end - i - 1, etag) == 0) return true;
      i = end + 1;
    } else {
      const size_t end = s.find(',', i);
      i = end == std::string::npos ? s.size() : end;  // unquoted junk: skip it
    }
  }
  return false;
}

// ------------------------------------------------------------------ JSON text
bool utf8Valid(const char *s, size_t n) {
  const unsigned char *p = (const unsigned char *)s;
  for (size_t i = 0; i < n;) {
    const size_t len = utf8Seq(p + i, n - i);
    if (!len) return false;
    i += len;
  }
  return true;
}

void sanitizeUtf8(std::string *s) {
  if (utf8Valid(s->data(), s->size())) return;
  std::string o;
  o.reserve(s->size() + 8);
  const unsigned char *p = (const unsigned char *)s->data();
  const size_t n = s->size();
  for (size_t i = 0; i < n;) {
    const size_t len = utf8Seq(p + i, n - i);
    if (len) {
      o.append((const char *)p + i, len);
      i += len;
    } else {
      o += REPLACEMENT;
      i++;
    }
  }
  s->swap(o);
}

void jsonEscape(std::string *out, const char *s, size_t n) {
  const unsigned char *p = (const unsigned char *)s;
  for (size_t i = 0; i < n;) {
    const unsigned char c = p[i];
    if (c < 0x80) {
      switch (c) {
        case '"': *out += "\\\""; break;
        case '\\': *out += "\\\\"; break;
        case '\n': *out += "\\n"; break;
        case '\r': *out += "\\r"; break;
        case '\t': *out += "\\t"; break;
        default:
          if (c < 0x20 || c == 0x7F) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            *out += b;
          } else {
            *out += (char)c;
          }
      }
      i++;
      continue;
    }
    const size_t len = utf8Seq(p + i, n - i);
    if (len) {
      out->append((const char *)p + i, len);
      i += len;
    } else {
      *out += REPLACEMENT;
      i++;
    }
  }
}

// ------------------------------------------------------------------ streaming base64

namespace {
int b64Val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}
}  // namespace

void Base64Decoder::flush(size_t n) {
  if (n && sink_) sink_(ctx_, buf_, n);
  bn_ = 0;
}

bool Base64Decoder::feed(const char *s, size_t n) {
  for (size_t i = 0; i < n && !err_; i++) {
    const char c = s[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (c == '=') {
      // Padding ends a quantum of 2 sextets ("xx==") or 3 ("xxx=").
      if (have_ < 2 || pad_ + have_ >= 4) {
        err_ = true;
        break;
      }
      pad_++;
      if (have_ + pad_ == 4) {
        if (have_ == 2) buf_[bn_++] = (uint8_t)(acc_ >> 4);
        else {
          buf_[bn_++] = (uint8_t)(acc_ >> 10);
          buf_[bn_++] = (uint8_t)(acc_ >> 2);
        }
        out_ += (uint64_t)(have_ - 1);
        have_ = 0;
        acc_ = 0;
        pad_ = 4;  // done: nothing may follow
      }
      continue;
    }
    const int v = b64Val(c);
    if (v < 0 || pad_) {
      err_ = true;
      break;
    }
    acc_ = acc_ << 6 | (uint32_t)v;
    if (++have_ == 4) {
      buf_[bn_++] = (uint8_t)(acc_ >> 16);
      buf_[bn_++] = (uint8_t)(acc_ >> 8);
      buf_[bn_++] = (uint8_t)acc_;
      out_ += 3;
      have_ = 0;
      acc_ = 0;
      if (bn_ + 3 > sizeof buf_) flush(bn_);
    }
  }
  flush(bn_);
  return !err_;
}

bool Base64Decoder::finish() {
  flush(bn_);
  if (pad_ && pad_ != 4) err_ = true;  // "xx=" without its second '='
  return !err_ && have_ == 0;
}

// ------------------------------------------------------------------ JSON string streaming

void JsonStringStream::flushOut() {
  if (on_ && sink_) sink_(ctx_, out_, on_);
  on_ = 0;
}

void JsonStringStream::emit(char c) {
  out_[on_++] = c;
  if (on_ == sizeof out_) flushOut();
}

void JsonStringStream::feed(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++) {
    const char c = s[i];
    switch (state_) {
      case Done: flushOut(); return;
      case Outside:
        if (c == '"') {
          state_ = InString;
          cur_.clear();
          curOverflow_ = false;
          esc_ = false;
          uni_ = 0;
        }
        break;
      case InString:
      case Value: {
        char ch = 0;
        bool have = false;
        if (uni_) {
          uni_--;
          break;
        }
        if (esc_) {
          esc_ = false;
          have = true;
          switch (c) {
            case 'n': ch = '\n'; break;
            case 'r': ch = '\r'; break;
            case 't': ch = '\t'; break;
            case 'b': ch = '\b'; break;
            case 'f': ch = '\f'; break;
            case 'u': ch = '?'; uni_ = 4; break;
            default: ch = c;  // \" \\ \/ and anything else as itself
          }
        } else if (c == '\\') {
          esc_ = true;
        } else if (c == '"') {
          if (state_ == Value) {
            state_ = Done;
            flushOut();
            return;
          }
          state_ = !curOverflow_ && cur_ == key_ ? AfterKey : Outside;
        } else {
          ch = c;
          have = true;
        }
        if (!have) break;
        if (state_ == Value) emit(ch);
        else if (cur_.size() <= key_.size()) cur_ += ch;
        else curOverflow_ = true;
        break;
      }
      case AfterKey:
      case BeforeValue:
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') break;
        if (state_ == AfterKey && c == ':') {
          state_ = BeforeValue;
          break;
        }
        if (state_ == BeforeValue && c == '"') {
          state_ = Value;
          esc_ = false;
          uni_ = 0;
          break;
        }
        // Not "key": "string": look at this character again from outside.
        state_ = Outside;
        i--;
        break;
    }
  }
  flushOut();
}

}  // namespace webutil
