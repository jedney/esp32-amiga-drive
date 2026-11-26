// net.h - Wi-Fi (IPv4 only): the setup access point at 1.2.3.4 with a captive DNS, joining the
// user's network with fallback to the setup network, mDNS (amigadrive.local) and SNTP.
// ESP-IDF esp_wifi/esp_netif directly. Everything runs in the `net` task on core 1; the event
// handlers (on the default event loop, core 0) only queue the event. Settings: groups wifi,
// net and time (docs/DESIGN.md, "Network"). Console: wifi, net, ip.
#pragma once
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "app.h"

namespace net {

enum class State {
  SetupAp,     // no saved network (or setup forced): the setup network only
  Joining,     // connecting to the saved network
  Connected,   // joined, with an address
  FallbackAp,  // the saved network couldn't be joined: setup network up, retrying every 120 s
};
const char *stateName(State s);  // "setup", "joining", "connected", "fallback"

struct Status {
  State state = State::SetupAp;
  std::string ssid;        // the saved (or joining) network
  uint32_t ip = 0, mask = 0, gw = 0, dns = 0;  // the station's IPv4 address (host order), 0 = none
  int rssi = 0, channel = 0;
  bool apUp = false;       // the setup network is on
  bool apForced = false;   // forced on (`wifi ap on`, BOOT held 10 s)
  int apClients = 0;
  std::string apSsid;
  std::string host;        // mDNS name, without ".local"
  std::string lastError;   // the last join failure, plain language ("" = none)
  bool timeValid = false;
};

// Registers the settings and commands, creates the interfaces and starts Wi-Fi. Call after
// settings::begin() and console::begin(), from a task on core 1 (Wi-Fi's interrupt is allocated
// on the core that initialises it).
void begin();

Status status();
// One line for `status`: wifi: connected "Home" 192.168.1.50 (-58 dBm)  ap: off
std::string statusLine();
// time: 2026-11-26 14:03:12 NZDT (Pacific/Auckland), or "time: not set (...)"
std::string clockLine();

// Joins a network: saves wifi.ssid and wifi.pass, keeps the setup network up if it is, and
// reports the outcome once (from the net task): ok with the address, or a plain-language error
// ("Wrong password", "Network not found", "No IP address from the router").
using JoinResult = std::function<void(bool ok, uint32_t ip, const std::string &error)>;
void join(const std::string &ssid, const std::string &pass, JoinResult cb = nullptr);

// Clears the saved network and goes to the setup network.
void forget();

// Forces the setup network on (AP only, the saved network is kept for a restart or `wifi join`),
// or (false) back to automatic.
void forceSetupAp(bool on = true);

struct ScanResult {
  std::string ssid;
  int rssi;
  bool secure;
  int channel;
};
// Scans (blocks for about 2-4 s; not from the net task). De-duplicated by name, strongest first.
bool scan(std::vector<ScanResult> &out, std::string *err = nullptr);

// The clock: valid once SNTP (or the browser) has set it (year >= 2026).
bool timeValid();
// Sets the clock from a browser's clock, only while it isn't valid. True if it was set.
bool setTimeFromClient(int64_t epochMs);

}  // namespace net
