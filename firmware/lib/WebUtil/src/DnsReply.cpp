// DnsReply.cpp - see DnsReply.h. Packet format: RFC 1035 §4.
#include "DnsReply.h"

#include <string.h>

namespace dns {

namespace {

constexpr uint16_t TYPE_A = 1, TYPE_ANY = 255, CLASS_IN = 1, CLASS_ANY = 255;

uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
void put16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}

}  // namespace

bool buildReply(const uint8_t *q, size_t len, uint32_t ip, uint8_t *out, size_t outCap, size_t *outLen) {
  if (!q || !out || len < HEADER) return false;
  const uint16_t flags = be16(q + 2);
  if (flags & 0x8000) return false;           // QR: a response, not a query
  if ((flags >> 11 & 0xF) != 0) return false;  // opcode: only standard queries
  if (be16(q + 4) == 0) return false;          // QDCOUNT

  // The first question's name: labels of 1..63 bytes, ending with a zero byte, at most 255 bytes
  // in all. A compression pointer (top bits set) or reserved label type is malformed here.
  size_t p = HEADER;
  for (;;) {
    if (p >= len) return false;
    const uint8_t n = q[p];
    if (n == 0) break;
    if (n & 0xC0) return false;
    p += 1 + n;
    if (p - HEADER > 255) return false;
  }
  p++;  // the zero byte
  if (p + 4 > len) return false;
  const uint16_t qtype = be16(q + p), qclass = be16(q + p + 2);
  p += 4;
  const size_t qEnd = p;  // header + first question

  const bool answer = (qtype == TYPE_A || qtype == TYPE_ANY) && (qclass == CLASS_IN || qclass == CLASS_ANY);
  const size_t total = qEnd + (answer ? 16 : 0);
  if (total > outCap) return false;

  memcpy(out, q, qEnd);
  // Flags: QR, opcode 0, AA, RD copied, RA, RCODE 0 (no error).
  put16(out + 2, (uint16_t)(0x8000 | 0x0400 | (flags & 0x0100) | 0x0080));
  put16(out + 4, 1);               // QDCOUNT
  put16(out + 6, answer ? 1 : 0);  // ANCOUNT
  put16(out + 8, 0);               // NSCOUNT
  put16(out + 10, 0);              // ARCOUNT (an EDNS OPT record in the query isn't echoed)
  if (answer) {
    uint8_t *a = out + qEnd;
    put16(a, 0xC000 | HEADER);  // name: pointer to the question's name
    put16(a + 2, TYPE_A);
    put16(a + 4, CLASS_IN);
    put16(a + 6, (uint16_t)(TTL >> 16));
    put16(a + 8, (uint16_t)TTL);
    put16(a + 10, 4);  // RDLENGTH
    a[12] = (uint8_t)(ip >> 24);
    a[13] = (uint8_t)(ip >> 16);
    a[14] = (uint8_t)(ip >> 8);
    a[15] = (uint8_t)ip;
  }
  *outLen = total;
  return true;
}

}  // namespace dns
