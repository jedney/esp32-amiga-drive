// DnsReply.h - the captive DNS server's packet builder: every A query is answered with one
// address. Plain C++17, bounds-checked, no allocation.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace dns {

constexpr size_t HEADER = 12;
constexpr uint32_t TTL = 60;  // seconds

// Builds the reply to a DNS query.
// - A standard query (QR=0, opcode 0) with at least one question gets a reply with the first
//   question copied (QDCOUNT=1; further questions are ignored).
// - Class IN (or ANY) with type A (or ANY) gets one answer: `ip` (host order), TTL 60.
//   Other types (AAAA, ...) get NOERROR with no answers.
// - Malformed packets (short, a response, another opcode, no question, a bad or compressed
//   name, a truncated question) return false: the caller drops them.
// outCap must hold the reply (question + 28 bytes); false if it doesn't.
bool buildReply(const uint8_t *query, size_t len, uint32_t ip, uint8_t *out, size_t outCap, size_t *outLen);

}  // namespace dns
