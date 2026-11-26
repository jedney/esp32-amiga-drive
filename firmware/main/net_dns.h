// net_dns.h - the captive DNS server of the setup network: while the setup access point is up,
// every A query to 1.2.3.4:53 is answered with 1.2.3.4, so phones open the admin page by
// themselves. A small task on core 1; the packet builder is lib/WebUtil (dns::buildReply).
#pragma once
#include <stdint.h>

namespace netdns {

// Creates the task (idle until enabled). `ip`: the address to bind and to answer with (host order).
void begin(uint32_t ip);
// Answer queries (true) or close the socket (false). Called by net when the AP goes up or down.
void enable(bool on);
uint32_t answered();  // replies sent since boot

}  // namespace netdns
