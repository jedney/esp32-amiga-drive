// net_dns.cpp - see net_dns.h.
#include "net_dns.h"

#include <esp_heap_caps.h>
#include <lwip/sockets.h>
#include <string.h>

#include <atomic>

#include "DnsReply.h"
#include "app.h"

namespace netdns {

namespace {

uint32_t addr;
std::atomic<bool> wanted{false};
std::atomic<uint32_t> count{0};
TaskHandle_t task;

// Serves until `wanted` goes false (checked every 500 ms), then closes the socket.
void serve() {
  const int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s < 0) {
    delay(1000);
    return;
  }
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(53);
  a.sin_addr.s_addr = htonl(addr);
  timeval tv = {0, 500000};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  if (bind(s, (sockaddr *)&a, sizeof a) < 0) {
    close(s);
    delay(1000);  // the AP interface may not have its address yet
    return;
  }
  uint8_t in[512], out[512 + 16];
  while (wanted) {
    sockaddr_in from = {};
    socklen_t fl = sizeof from;
    const int n = recvfrom(s, in, sizeof in, 0, (sockaddr *)&from, &fl);
    if (n <= 0) continue;  // timeout: check `wanted`
    size_t len = 0;
    if (!dns::buildReply(in, (size_t)n, addr, out, sizeof out, &len)) continue;  // malformed: dropped
    sendto(s, out, len, 0, (sockaddr *)&from, fl);
    count++;
  }
  close(s);
}

void run(void *) {
  for (;;) {
    if (!wanted) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      continue;
    }
    serve();
  }
}

}  // namespace

void begin(uint32_t ip) {
  if (task) return;
  addr = ip;
  // Its stack is in PSRAM (internal RAM is short).
  if (xTaskCreatePinnedToCoreWithCaps(run, "dns", 3072, nullptr, 2, &task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    task = nullptr;
    CONSOLE.println("  ! dns: no memory for its task; the setup network's name lookups won't answer");
  }
}

void enable(bool on) {
  wanted = on;
  if (on && task) xTaskNotifyGive(task);
}

uint32_t answered() { return count; }

}  // namespace netdns
