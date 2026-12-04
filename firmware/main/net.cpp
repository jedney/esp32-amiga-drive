// net.cpp - see net.h and docs/DESIGN.md, "Network".
//
// Threads: the Wi-Fi and IP event handlers run on the default event loop task, which ESP-IDF
// pins to core 0 (beside the Greaseweazle protocol task), so they only queue the event. Requests
// from other tasks (join, forget, ...) are queued too. The `net` task (core 1) owns the state and
// every esp_wifi call except the scan, and publishes a Status copy under a mutex.
#include "net.h"

#include <dhcpserver/dhcpserver.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_netif_sntp.h>
#include <esp_wifi.h>
#include <lwip/inet.h>
#include <mdns.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <mutex>

#include "IpAllowlist.h"
#include "console.h"
#include "net_dns.h"
#include "settings_nvs.h"

namespace net {

namespace {

constexpr uint32_t AP_IP = 0x01020304;  // 1.2.3.4 (D2)
constexpr uint32_t JOIN_WINDOW_MS = 30000;      // a join that hasn't worked by then falls back to the AP
constexpr uint32_t RETRY_MS = 120000;           // fallback: try the saved network again this often
constexpr uint32_t RETRY_BUSY_MS = 10000;       // ... later, while a device is on the setup network
constexpr uint32_t AP_OFF_AFTER_JOIN_MS = 60000;  // time for the page to show the new address
constexpr uint32_t RECONNECT_MS = 1500;         // between attempts within the join window
constexpr uint32_t RECONFIG_MS = 2000;          // settle time after a Wi-Fi setting changes
constexpr int AP_MAX_CLIENTS = 4;
constexpr const char *CAPTIVE_URI = "http://1.2.3.4/";  // DHCP option 114; must stay valid

// ------------------------------------------------------------------ settings
struct Zone {
  const char *id, *posix, *label;
};
// IANA names as the stored values (stable, and what a browser reports), mapped to POSIX TZ rules.
const Zone ZONES[] = {
    {"UTC", "UTC0", "UTC"},
    {"Pacific/Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3", "New Zealand"},
    {"Australia/Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3", "Australia: Sydney, Melbourne, Canberra, Hobart"},
    {"Australia/Brisbane", "AEST-10", "Australia: Brisbane"},
    {"Australia/Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3", "Australia: Adelaide"},
    {"Australia/Darwin", "ACST-9:30", "Australia: Darwin"},
    {"Australia/Perth", "AWST-8", "Australia: Perth"},
    {"Asia/Tokyo", "JST-9", "Japan, Korea"},
    {"Asia/Shanghai", "CST-8", "China, Hong Kong, Taiwan, Singapore, Malaysia"},
    {"Asia/Kolkata", "IST-5:30", "India"},
    {"Asia/Dubai", "<+04>-4", "United Arab Emirates"},
    {"Europe/Moscow", "MSK-3", "Moscow"},
    {"Africa/Johannesburg", "SAST-2", "South Africa"},
    {"Europe/Helsinki", "EET-2EEST,M3.5.0/3,M10.5.0/4", "Eastern Europe: Finland, Greece, Romania"},
    {"Europe/Berlin", "CET-1CEST,M3.5.0,M10.5.0/3", "Central Europe: Germany, France, Italy, Spain, Sweden"},
    {"Europe/London", "GMT0BST,M3.5.0/1,M10.5.0", "United Kingdom, Ireland, Portugal"},
    {"America/Sao_Paulo", "<-03>3", "Brazil (Sao Paulo), Argentina"},
    {"America/New_York", "EST5EDT,M3.2.0,M11.1.0", "US and Canada: Eastern"},
    {"America/Chicago", "CST6CDT,M3.2.0,M11.1.0", "US and Canada: Central"},
    {"America/Denver", "MST7MDT,M3.2.0,M11.1.0", "US and Canada: Mountain"},
    {"America/Phoenix", "MST7", "US: Arizona"},
    {"America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0", "US and Canada: Pacific"},
    {"America/Anchorage", "AKST9AKDT,M3.2.0,M11.1.0", "US: Alaska"},
    {"Pacific/Honolulu", "HST10", "US: Hawaii"},
};

bool checkIpv4OrEmpty(std::string &v, std::string *err) {
  uint32_t ip;
  if (v.empty() || ipallow::parseIp(v, &ip)) return true;
  if (err) *err = "'" + v + "' isn't an IPv4 address (four numbers 0-255, like 192.168.1.50).";
  return false;
}

bool checkRange(std::string &v, std::string *err) {
  ipallow::Entry e;
  if (!ipallow::parse(v, &e, err)) return false;
  v = e.str();
  return true;
}

settings::Def def(const char *key, const char *group, const char *label, const char *tip, settings::Type type,
                  const char *dflt, int order) {
  settings::Def d;
  d.key = key;
  d.group = group;
  d.label = label;
  d.tip = tip;
  d.type = type;
  d.def = dflt;
  d.order = order;
  return d;
}

void registerSettings() {
  using settings::Type;
  settings::Registry &r = settings::registry();
  r.addGroup({"wifi", "Wi-Fi", "Your home Wi-Fi network, and the drive's own setup network.", "wifi", 40});
  r.addGroup({"net", "Network access", "Which computers and phones can open the admin page.", "shield", 50});
  r.addGroup({"time", "Time", "The drive's clock, used for times in logs and backups.", "clock", 60});

  settings::Def d = def("wifi.ssid", "wifi", "Network name", "The name of your home Wi-Fi network.", Type::String, "", 1);
  d.maxLen = 32;
  r.add(d);
  d = def("wifi.pass", "wifi", "Password", "Your Wi-Fi password. It's stored on the drive and never shown again.",
          Type::Secret, "", 2);
  d.maxLen = 64;
  r.add(d);
  d = def("wifi.host", "wifi", "Drive name", "The drive's network name: http://amigadrive.local", Type::String,
          "amigadrive", 3);
  d.minLen = 1;
  d.maxLen = 32;
  d.pattern = "a-z0-9\\-";
  r.add(d);
  d = def("wifi.ipMode", "wifi", "Address", "Get an address from your router (automatic), or use a fixed one.",
          Type::Enum, "dhcp", 4);
  d.options = {{"dhcp", "Automatic (DHCP)", "Your router gives the drive an address."},
               {"static", "Fixed", "Use the address below."}};
  d.advanced = true;
  r.add(d);
  const struct {
    const char *key, *label, *tip;
  } ADDR[] = {{"wifi.ip", "Fixed address", "The drive's own address, when Address is Fixed."},
              {"wifi.mask", "Subnet mask", "Usually 255.255.255.0."},
              {"wifi.gw", "Router", "Your router's address (the gateway)."},
              {"wifi.dns", "DNS server", "Usually your router's address."}};
  int order = 5;
  for (const auto &a : ADDR) {
    d = def(a.key, "wifi", a.label, a.tip, Type::String, "", order++);
    d.maxLen = 15;
    d.pattern = "0-9.";
    d.check = checkIpv4OrEmpty;
    d.advanced = true;
    r.add(d);
  }
  d = def("ap.ssid", "wifi", "Setup network name", "The drive's own setup network name.", Type::String,
          "RetroAmigaDrive", 10);
  d.minLen = 1;
  d.maxLen = 32;
  r.add(d);
  d = def("ap.pass", "wifi", "Setup network password", "The setup network password (at least 8 characters).",
          Type::String, "retroamigadrive", 11);
  d.minLen = 8;
  d.maxLen = 63;
  r.add(d);
  d = def("ap.mode", "wifi", "Setup network", "When the drive's own setup network is on.", Type::Enum, "auto", 12);
  d.options = {{"auto", "Automatic", "Only when the drive isn't connected to your Wi-Fi."},
               {"always", "Always on", "Keep the setup network on all the time."}};
  r.add(d);
  d = def("ap.channel", "wifi", "Setup network channel", "The Wi-Fi channel of the setup network.", Type::Int, "6", 13);
  d.min = 1;
  d.max = 13;
  d.advanced = true;
  r.add(d);

  std::string defaults;
  for (const std::string &s : ipallow::Allowlist::defaultStrings()) defaults += (defaults.empty() ? "" : "\n") + s;
  d = def("net.allow", "net", "Allowed addresses",
          "Computers and phones on these addresses can open the admin page.", Type::StringList, defaults.c_str(), 1);
  d.maxLen = 18;
  d.pattern = "0-9./";
  d.check = checkRange;
  r.add(d);

  d = def("time.zone", "time", "Time zone", "Used for times in logs and backups.", Type::Enum, "Pacific/Auckland", 1);
  for (const Zone &z : ZONES) d.options.push_back({z.id, z.label, z.posix});
  r.add(d);
}

// ------------------------------------------------------------------ shared state
enum class Msg : uint8_t {
  StaStart, StaConnected, StaDisconnected, GotIp, LostIp, ApClients,  // from the event loop
  Join, Forget, ApForce, ApAuto, Reconfig, ApReconfig, HostChanged,    // requests
};
struct Event {
  Msg msg;
  int arg;
};

QueueHandle_t queue;
esp_netif_t *staIf, *apIf;
std::mutex mtx;  // st, pendingCb
Status st;
JoinResult pendingCb;
std::atomic<int> quietSettings{0};  // >0 while join()/forget() write the Wi-Fi settings themselves
std::atomic<bool> synced{false};

void post(Msg m, int arg = 0) {
  if (queue) {
    Event e{m, arg};
    xQueueSend(queue, &e, 0);
  }
}

std::string ipText(uint32_t ip) { return ipallow::ipStr(ip); }

std::string setting(const char *key) { return settings::registry().get(key); }

// ------------------------------------------------------------------ the net task
class Machine {
public:
  void start();
  void handle(const Event &e);
  void tick();

private:
  void startJoin(bool fromUi);
  void enterSetup(bool forced);
  void joinFailed();
  void connected(uint32_t ip, uint32_t mask, uint32_t gw);
  void setAp(bool on);
  void applyAp();
  bool apWantedNow() const { return apWanted_ || setting("ap.mode") == "always"; }
  void startServices();
  void publish();
  void finishJoin(bool ok, const std::string &err);
  std::string reasonText() const;

  State state_ = State::SetupAp;
  bool staStarted_ = false, staLinked_ = false, sawLink_ = false;
  bool apOn_ = false, apWanted_ = false, forced_ = false, fromUi_ = false;
  bool attempt_ = false;  // fallback: a retry is running
  int reason_ = 0;
  int apClients_ = 0;
  uint32_t ip_ = 0, mask_ = 0, gw_ = 0, dns_ = 0;
  int rssi_ = 0, channel_ = 0;
  uint32_t joinStart_ = 0, connectAt_ = 0, nextRetry_ = 0, apOffAt_ = 0, reconfigAt_ = 0, lastRssi_ = 0;
  bool connectPending_ = false, reconfigPending_ = false, apOffPending_ = false;
  bool mdnsOn_ = false, sntpOn_ = false, syncLogged_ = false;
  std::string ssid_, error_;
};

Machine machine;

std::string Machine::reasonText() const {
  switch (reason_) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
      return "Wrong password";
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
      return "Network not found";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
      return "Network found, but its security isn't supported (it needs WPA2 or WPA3)";
    default:
      break;
  }
  if (sawLink_) return "No IP address from the router";
  return reason_ ? "Couldn't connect (Wi-Fi reason " + std::to_string(reason_) + ")" : "Couldn't connect";
}

void Machine::publish() {
  std::lock_guard<std::mutex> l(mtx);
  st.state = state_;
  st.ssid = ssid_;
  st.ip = ip_;
  st.mask = mask_;
  st.gw = gw_;
  st.dns = dns_;
  st.rssi = rssi_;
  st.channel = channel_;
  st.apUp = apOn_;
  st.apForced = forced_;
  st.apClients = apClients_;
  st.apSsid = setting("ap.ssid");
  st.host = setting("wifi.host");
  st.lastError = error_;
  st.timeValid = timeValid();
}

void Machine::finishJoin(bool ok, const std::string &err) {
  JoinResult cb;
  {
    std::lock_guard<std::mutex> l(mtx);
    std::swap(cb, pendingCb);
  }
  if (cb) cb(ok, ok ? ip_ : 0, err);
}

void Machine::setAp(bool on) {
  if (on == apOn_) return;
  if (on) {
    wifi_config_t c = {};
    const std::string ssid = setting("ap.ssid"), pass = setting("ap.pass");
    memcpy(c.ap.ssid, ssid.data(), std::min(ssid.size(), sizeof c.ap.ssid));
    c.ap.ssid_len = (uint8_t)std::min(ssid.size(), sizeof c.ap.ssid);
    memcpy(c.ap.password, pass.data(), std::min(pass.size(), sizeof c.ap.password - 1));
    c.ap.channel = (uint8_t)settings::registry().getInt("ap.channel");
    c.ap.authmode = WIFI_AUTH_WPA2_PSK;
    c.ap.max_connection = AP_MAX_CLIENTS;
    c.ap.pmf_cfg.required = false;
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &c);
    apOn_ = true;
    netdns::enable(true);
    CONSOLE.printf("wifi: setup network %s at 1.2.3.4\n", ssid.c_str());
  } else {
    netdns::enable(false);
    esp_wifi_set_mode(WIFI_MODE_STA);
    apOn_ = false;
    apClients_ = 0;
    CONSOLE.println("wifi: setup network off");
  }
  publish();
}

// Re-applies the setup network's settings and ap.mode.
void Machine::applyAp() {
  if (apOn_) {  // new name, password or channel: restart it
    setAp(false);
  }
  setAp(apWantedNow());
}

void Machine::startServices() {
  const std::string host = setting("wifi.host");
  if (!mdnsOn_ && mdns_init() == ESP_OK) {
    mdnsOn_ = true;
    mdns_hostname_set(host.c_str());
    mdns_instance_name_set("Retro Amiga Drive");
    mdns_txt_item_t txt[] = {{"path", "/"}};
    mdns_service_add(nullptr, "_http", "_tcp", 80, txt, 1);
  }
  if (!sntpOn_) {
    esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    c.sync_cb = [](struct timeval *) { synced = true; };
    sntpOn_ = esp_netif_sntp_init(&c) == ESP_OK;
  }
}

void Machine::startJoin(bool fromUi) {
  reconfigPending_ = false;  // this join uses the settings as they are now
  ssid_ = setting("wifi.ssid");
  if (ssid_.empty()) {
    enterSetup(false);
    return;
  }
  const std::string pass = setting("wifi.pass");
  wifi_config_t c = {};
  memcpy(c.sta.ssid, ssid_.data(), std::min(ssid_.size(), sizeof c.sta.ssid));
  memcpy(c.sta.password, pass.data(), std::min(pass.size(), sizeof c.sta.password));
  // A password means a secured network: WPA2 at least (WPA3 too), so a fake open network with
  // the same name isn't joined.
  c.sta.threshold.authmode = pass.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
  c.sta.pmf_cfg.capable = true;
  c.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
  c.sta.ft_enabled = true;  // 802.11r (FT-PSK), common on mesh systems
  c.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;  // the strongest access point of a mesh
  c.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

  if (staLinked_ || state_ == State::Joining || attempt_) esp_wifi_disconnect();
  esp_wifi_set_config(WIFI_IF_STA, &c);
  esp_netif_set_hostname(staIf, setting("wifi.host").c_str());

  // Address: DHCP, or the fixed one (applied before connecting: esp_netif then reports it as
  // soon as the link is up).
  bool fixed = false;
  if (setting("wifi.ipMode") == "static") {
    uint32_t ip, mask, gw = 0, dns = 0;
    if (ipallow::parseIp(setting("wifi.ip"), &ip) && ipallow::parseIp(setting("wifi.mask"), &mask)) {
      ipallow::parseIp(setting("wifi.gw"), &gw);
      ipallow::parseIp(setting("wifi.dns"), &dns);
      esp_netif_dhcpc_stop(staIf);
      esp_netif_ip_info_t info = {};
      info.ip.addr = htonl(ip);
      info.netmask.addr = htonl(mask);
      info.gw.addr = htonl(gw);
      esp_netif_set_ip_info(staIf, &info);
      if (dns || gw) {
        esp_netif_dns_info_t d = {};
        d.ip.type = ESP_IPADDR_TYPE_V4;
        d.ip.u_addr.ip4.addr = htonl(dns ? dns : gw);
        esp_netif_set_dns_info(staIf, ESP_NETIF_DNS_MAIN, &d);
      }
      fixed = true;
    } else {
      CONSOLE.println("  ! wifi: Address is Fixed but wifi.ip or wifi.mask isn't set: using DHCP");
    }
  }
  if (!fixed) {
    esp_netif_dhcp_status_t s;
    if (esp_netif_dhcpc_get_status(staIf, &s) == ESP_OK && s == ESP_NETIF_DHCP_STOPPED) {
      esp_netif_ip_info_t none = {};
      esp_netif_set_ip_info(staIf, &none);
      esp_netif_dhcpc_start(staIf);
    }
  }

  // The setup network stays up if it is (so a browser on it sees the result), unless forced.
  forced_ = false;
  apWanted_ = apOn_;
  apOffPending_ = false;
  state_ = State::Joining;
  fromUi_ = fromUi;
  attempt_ = false;
  reason_ = 0;
  sawLink_ = false;
  error_.clear();
  ip_ = 0;
  joinStart_ = millis();
  connectPending_ = true;
  connectAt_ = millis() + 500;  // after the disconnect (if any) has been reported
  CONSOLE.printf("wifi: joining \"%s\"\n", ssid_.c_str());
  publish();
}

void Machine::enterSetup(bool forced) {
  if (staLinked_ || state_ == State::Joining || attempt_) esp_wifi_disconnect();
  if (mdnsOn_) {
    mdns_free();
    mdnsOn_ = false;
  }
  state_ = State::SetupAp;
  forced_ = forced;
  reconfigPending_ = false;
  attempt_ = connectPending_ = apOffPending_ = false;
  ip_ = 0;
  apWanted_ = true;
  if (apOn_) CONSOLE.printf("wifi: setup network %s at 1.2.3.4\n", setting("ap.ssid").c_str());
  setAp(true);
  publish();
}

void Machine::joinFailed() {
  error_ = reasonText();
  esp_wifi_disconnect();
  connectPending_ = false;
  state_ = State::FallbackAp;
  attempt_ = false;
  nextRetry_ = millis() + RETRY_MS;
  CONSOLE.printf("wifi: couldn't join \"%s\": %s. Retrying every %lu minutes.\n", ssid_.c_str(), error_.c_str(),
                 (unsigned long)(RETRY_MS / 60000));
  apWanted_ = true;
  setAp(true);
  publish();
  finishJoin(false, error_);
}

void Machine::connected(uint32_t ip, uint32_t mask, uint32_t gw) {
  ip_ = ip;
  mask_ = mask;
  gw_ = gw;
  esp_netif_dns_info_t d = {};
  dns_ = esp_netif_get_dns_info(staIf, ESP_NETIF_DNS_MAIN, &d) == ESP_OK ? ntohl(d.ip.u_addr.ip4.addr) : 0;
  const bool wasConnected = state_ == State::Connected;
  state_ = State::Connected;
  attempt_ = connectPending_ = false;
  error_.clear();
  wifi_ap_record_t rec;
  if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) {
    rssi_ = rec.rssi;
    channel_ = rec.primary;
  }
  startServices();
  if (!wasConnected)
    CONSOLE.printf("wifi: joined \"%s\" as %s (%s.local)\n", ssid_.c_str(), ipText(ip).c_str(),
                   setting("wifi.host").c_str());
  // The setup network: off now after a boot-time join; after a join from the setup network (or
  // with a device still on it), in 60 s, so the page there can show the new address.
  apWanted_ = false;
  if (apOn_ && !apWantedNow()) {
    if (fromUi_ || apClients_ > 0) {
      apOffPending_ = true;
      apOffAt_ = millis() + AP_OFF_AFTER_JOIN_MS;
      CONSOLE.printf("wifi: setup network turns off in %lu s\n", (unsigned long)(AP_OFF_AFTER_JOIN_MS / 1000));
    } else {
      setAp(false);
    }
  }
  publish();
  finishJoin(true, "");
}

void Machine::start() {
  esp_wifi_set_mode(WIFI_MODE_STA);  // the setup network is added once the station has started
  esp_wifi_start();
  publish();
}

void Machine::handle(const Event &e) {
  switch (e.msg) {
    case Msg::StaStart:
      staStarted_ = true;
      if (setting("ap.mode") == "always") setAp(true);
      startJoin(false);  // or the setup network, without a saved one
      break;
    case Msg::StaConnected:
      staLinked_ = true;
      sawLink_ = true;
      break;
    case Msg::StaDisconnected:
      staLinked_ = false;
      // Our own esp_wifi_disconnect() (a new join) reports "leaving": not a failure.
      if (e.arg != WIFI_REASON_ASSOC_LEAVE) reason_ = e.arg;
      ip_ = 0;
      if (state_ == State::Connected) {
        CONSOLE.printf("wifi: lost \"%s\" (Wi-Fi reason %d); reconnecting\n", ssid_.c_str(), e.arg);
        state_ = State::Joining;
        fromUi_ = false;
        sawLink_ = false;
        joinStart_ = millis();
        connectPending_ = true;
        connectAt_ = millis() + RECONNECT_MS;
      } else if (state_ == State::Joining && !connectPending_) {
        connectPending_ = true;
        connectAt_ = millis() + RECONNECT_MS;
      } else if (state_ == State::FallbackAp && attempt_) {
        attempt_ = false;
        error_ = reasonText();
        nextRetry_ = millis() + RETRY_MS;
      }
      publish();
      break;
    case Msg::GotIp: {
      esp_netif_ip_info_t info;
      if (esp_netif_get_ip_info(staIf, &info) == ESP_OK && info.ip.addr)
        connected(ntohl(info.ip.addr), ntohl(info.netmask.addr), ntohl(info.gw.addr));
      break;
    }
    case Msg::LostIp:
      ip_ = 0;
      publish();
      break;
    case Msg::ApClients: {
      wifi_sta_list_t list;
      const int before = apClients_;
      apClients_ = esp_wifi_ap_get_sta_list(&list) == ESP_OK ? list.num : 0;
      if (apClients_ != before)
        CONSOLE.printf("wifi: %d device%s on the setup network\n", apClients_, apClients_ == 1 ? "" : "s");
      publish();
      break;
    }
    case Msg::Join:
      startJoin(true);
      break;
    case Msg::Forget:
      CONSOLE.println("wifi: saved network forgotten");
      ssid_.clear();
      error_.clear();
      enterSetup(false);
      break;
    case Msg::ApForce:
      CONSOLE.println("wifi: setup network forced on (the saved network is kept)");
      enterSetup(true);
      break;
    case Msg::ApAuto:
      forced_ = false;
      if (state_ == State::SetupAp && !setting("wifi.ssid").empty()) {
        startJoin(false);
      } else if (state_ == State::Connected) {
        apWanted_ = false;
        apOffPending_ = false;
        setAp(apWantedNow());
      }
      publish();
      break;
    case Msg::Reconfig:
      reconfigPending_ = true;
      reconfigAt_ = millis() + RECONFIG_MS;
      break;
    case Msg::ApReconfig:
      applyAp();
      break;
    case Msg::HostChanged: {
      const std::string host = setting("wifi.host");
      esp_netif_set_hostname(staIf, host.c_str());
      if (mdnsOn_) mdns_hostname_set(host.c_str());
      publish();
      break;
    }
  }
}

void Machine::tick() {
  const uint32_t now = millis();
  if (reconfigPending_ && (int32_t)(now - reconfigAt_) >= 0) {
    reconfigPending_ = false;
    if (!forced_ || !setting("wifi.ssid").empty()) startJoin(false);
  }
  switch (state_) {
    case State::Joining:
      if (connectPending_ && staStarted_ && (int32_t)(now - connectAt_) >= 0) {
        connectPending_ = false;
        esp_wifi_connect();
      }
      if (now - joinStart_ >= JOIN_WINDOW_MS) joinFailed();
      break;
    case State::FallbackAp:
      if (!attempt_ && (int32_t)(now - nextRetry_) >= 0) {
        if (apClients_ > 0) {  // a scan would take the radio off the setup network's channel
          nextRetry_ = now + RETRY_BUSY_MS;
        } else {
          attempt_ = true;
          sawLink_ = false;
          joinStart_ = now;
          esp_wifi_connect();
        }
      } else if (attempt_ && now - joinStart_ >= JOIN_WINDOW_MS) {
        esp_wifi_disconnect();
        attempt_ = false;
        error_ = reasonText();
        nextRetry_ = now + RETRY_MS;
        publish();
      }
      break;
    case State::Connected:
      if (apOffPending_ && (int32_t)(now - apOffAt_) >= 0) {
        apOffPending_ = false;
        if (!forced_) setAp(apWantedNow());
      }
      if (now - lastRssi_ >= 5000) {
        lastRssi_ = now;
        wifi_ap_record_t rec;
        if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) {
          rssi_ = rec.rssi;
          channel_ = rec.primary;
          publish();
        }
      }
      break;
    case State::SetupAp:
      break;
  }
  if (synced && !syncLogged_) {
    syncLogged_ = true;
    time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    char b[40];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S %Z", &tm);
    CONSOLE.printf("time: set from pool.ntp.org: %s\n", b);
    publish();
  }
}

void netTask(void *) {
  machine.start();
  for (;;) {
    Event e;
    if (xQueueReceive(queue, &e, pdMS_TO_TICKS(250)) == pdTRUE) machine.handle(e);
    machine.tick();
  }
}

// Runs on the default event loop task (core 0): queue and return.
void onEvent(void *, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT) {
    switch (id) {
      case WIFI_EVENT_STA_START: post(Msg::StaStart); break;
      case WIFI_EVENT_STA_CONNECTED: post(Msg::StaConnected); break;
      case WIFI_EVENT_STA_DISCONNECTED:
        post(Msg::StaDisconnected, ((wifi_event_sta_disconnected_t *)data)->reason);
        break;
      case WIFI_EVENT_AP_STACONNECTED:
      case WIFI_EVENT_AP_STADISCONNECTED: post(Msg::ApClients); break;
      default: break;
    }
  } else if (base == IP_EVENT) {
    if (id == IP_EVENT_STA_GOT_IP) post(Msg::GotIp);
    else if (id == IP_EVENT_STA_LOST_IP) post(Msg::LostIp);
  }
}

// The setup network's addressing (D2): 1.2.3.4/24, leases .10-.60, DNS and the captive-portal
// URI (DHCP option 114) pointing at the drive. Set while the DHCP server is stopped.
void configureApAddress() {
  esp_netif_dhcps_stop(apIf);
  esp_netif_ip_info_t ip = {};
  ip.ip.addr = htonl(AP_IP);
  ip.gw.addr = htonl(AP_IP);
  ip.netmask.addr = htonl(0xFFFFFF00u);
  esp_netif_set_ip_info(apIf, &ip);
  dhcps_lease_t lease = {};
  lease.enable = true;
  lease.start_ip.addr = htonl(0x0102030Au);  // 1.2.3.10
  lease.end_ip.addr = htonl(0x0102033Cu);    // 1.2.3.60
  esp_err_t e = esp_netif_dhcps_option(apIf, ESP_NETIF_OP_SET, ESP_NETIF_REQUESTED_IP_ADDRESS, &lease, sizeof lease);
  if (e != ESP_OK) CONSOLE.printf("  ! wifi: DHCP lease range: %s\n", esp_err_to_name(e));
  uint8_t offerDns = 1;
  esp_netif_dhcps_option(apIf, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offerDns, sizeof offerDns);
  esp_netif_dns_info_t dns = {};
  dns.ip.type = ESP_IPADDR_TYPE_V4;
  dns.ip.u_addr.ip4.addr = htonl(AP_IP);
  esp_netif_set_dns_info(apIf, ESP_NETIF_DNS_MAIN, &dns);
  e = esp_netif_dhcps_option(apIf, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI, (void *)CAPTIVE_URI,
                             strlen(CAPTIVE_URI));
  if (e != ESP_OK) CONSOLE.printf("  ! wifi: DHCP captive-portal option: %s\n", esp_err_to_name(e));
  esp_netif_dhcps_start(apIf);
}

void applyZone(const std::string &id) {
  const char *posix = "UTC0";
  for (const Zone &z : ZONES)
    if (id == z.id) posix = z.posix;
  setenv("TZ", posix, 1);
  tzset();
}

// ------------------------------------------------------------------ console
using console::Args;
using console::Out;

// Splits the words after `wifi join`: the network name (in "quotes" if it has spaces), then the
// password: the rest of the line (quotes around it are removed).
void splitJoin(const std::string &line, std::string &ssid, std::string &pass, bool &hasPass) {
  std::string s = trimmed(line);
  if (!s.empty() && s[0] == '"') {
    const size_t q = s.find('"', 1);
    ssid = s.substr(1, q == std::string::npos ? std::string::npos : q - 1);
    s = q == std::string::npos ? "" : trimmed(s.substr(q + 1));
  } else {
    const size_t sp = s.find(' ');
    ssid = s.substr(0, sp);
    s = sp == std::string::npos ? "" : trimmed(s.substr(sp + 1));
  }
  hasPass = !s.empty();
  if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
  pass = s;
}

// The rest of the line after word `n` of `a` (the words being split on spaces).
std::string after(const Args &a, size_t n) {
  std::string s = a.rest;
  for (size_t i = 1; i < n && !s.empty(); i++) {
    const size_t sp = s.find(' ');
    s = sp == std::string::npos ? "" : trimmed(s.substr(sp + 1));
  }
  return s;
}

// The line as echoed and logged: the password of `wifi join` masked.
std::string redactWifi(const Args &a) {
  if (a[1] != "join") return "";
  std::string ssid, pass;
  bool hasPass;
  splitJoin(after(a, 2), ssid, pass, hasPass);
  return a[0] + " join \"" + ssid + "\"" + (hasPass ? " ********" : "");
}

const char *bars(int rssi) {
  return rssi >= -55 ? "####" : rssi >= -67 ? "### " : rssi >= -75 ? "##  " : "#   ";
}

void printWifi(Out &out) {
  const Status s = status();
  out.printf("%s\n", statusLine().c_str());
  out.printf("  state: %s", stateName(s.state));
  if (!s.ssid.empty()) out.printf("   saved network: \"%s\"", s.ssid.c_str());
  out.println();
  if (s.state == State::Connected)
    out.printf("  address: %s   channel %d   signal %d dBm   http://%s.local\n", ipText(s.ip).c_str(), s.channel,
               s.rssi, s.host.c_str());
  if (!s.lastError.empty()) out.printf("  last join failure: %s\n", s.lastError.c_str());
  out.printf("  setup network \"%s\": %s%s, %d device%s, DNS answers %lu\n", s.apSsid.c_str(), s.apUp ? "on" : "off",
             s.apForced ? " (forced)" : "", s.apClients, s.apClients == 1 ? "" : "s",
             (unsigned long)netdns::answered());
  out.printf("  %s\n", clockLine().c_str());
}

// `wifi scantest <s>`: scans back to back for s seconds in a task of its own (core 1), printing
// only a summary. A load generator for the USB latency tests (TEST_PLAN L1-W): a scan takes the
// radio off channel and runs a lot of Wi-Fi code on core 1.
std::atomic<bool> scanTestRunning{false};

void scanTestTask(void *arg) {
  const uint32_t end = millis() + (uint32_t)(uintptr_t)arg * 1000u;
  int ok = 0, refused = 0;
  while ((int32_t)(millis() - end) < 0) {
    std::vector<ScanResult> v;
    if (scan(v)) {
      ok++;
    } else {
      refused++;
      delay(500);
    }
  }
  CONSOLE.printf("wifi: scan test done: %d scans, %d refused\n", ok, refused);
  scanTestRunning = false;
  vTaskDelete(nullptr);
}

bool cmdWifi(const Args &a, Out &out) {
  const std::string sub = a[1];
  if (sub == "scantest") {
    const int s = atoi(a[2].c_str());
    if (s < 1 || s > 3600) return false;
    if (scanTestRunning.exchange(true)) {
      out.println("  ! a scan test is already running");
      return true;
    }
    xTaskCreatePinnedToCore(scanTestTask, "scantest", 4096, (void *)(uintptr_t)s, 1, nullptr, 1);
    out.printf("  scanning back to back for %d s (summary at the end)\n", s);
    return true;
  }
  if (sub.empty()) {
    printWifi(out);
    return true;
  }
  if (sub == "scan") {
    std::vector<ScanResult> v;
    std::string err;
    if (!scan(v, &err)) {
      out.printf("  ! %s\n", err.c_str());
      return true;
    }
    if (v.empty()) out.println("  no networks found");
    for (const ScanResult &r : v)
      out.printf("  %s %4d dBm  ch %2d  %s  %s\n", bars(r.rssi), r.rssi, r.channel, r.secure ? "secured" : "open   ",
                 r.ssid.c_str());
    return true;
  }
  if (sub == "join") {
    std::string ssid, pass;
    bool hasPass;
    splitJoin(after(a, 2), ssid, pass, hasPass);
    if (ssid.empty()) return false;
    std::string err;
    if (!settings::registry().validate("wifi.ssid", ssid, &err) ||
        !settings::registry().validate("wifi.pass", pass, &err)) {
      out.printf("  ! %s\n", err.c_str());
      return true;
    }
    join(ssid, pass);
    out.printf("  joining \"%s\"; the result appears here (within 30 s)\n", ssid.c_str());
    return true;
  }
  if (sub == "forget") {
    forget();
    return true;
  }
  if (sub == "ap" && (a[2] == "on" || a[2] == "off")) {
    forceSetupAp(a[2] == "on");
    return true;
  }
  return false;
}

std::vector<ipallow::Entry> allowEntries() {
  std::vector<ipallow::Entry> v;
  for (const std::string &s : settings::registry().getList("net.allow")) {
    ipallow::Entry e;
    if (ipallow::parse(s, &e)) v.push_back(e);
  }
  return v;
}

bool saveAllow(const std::vector<ipallow::Entry> &v, Out &out) {
  std::string text, err;
  for (const ipallow::Entry &e : v) text += (text.empty() ? "" : "\n") + e.str();
  if (!settings::registry().set("net.allow", text, &err)) {
    out.printf("  ! %s\n", err.c_str());
    return false;
  }
  return true;
}

void printAllow(Out &out) {
  const std::vector<ipallow::Entry> v = allowEntries();
  out.println("allowed to open the admin page:");
  for (const ipallow::Entry &e : v) out.printf("  %s\n", e.str().c_str());
  if (v.empty()) out.println("  (none of your own: only devices on the setup network)");
  out.printf("  %s  always: the setup network\n", ipallow::apSubnet().str().c_str());
}

bool cmdNet(const Args &a, Out &out) {
  if (a[1] != "allow") return false;
  const std::string sub = a[2];
  if (sub.empty()) {
    printAllow(out);
    return true;
  }
  if (sub == "reset") {
    std::string err;
    settings::registry().reset("net.allow", &err);
    out.println("  restored the defaults (the private home-network ranges)");
    printAllow(out);
    return true;
  }
  if ((sub != "add" && sub != "remove") || a.size() != 4) return false;
  ipallow::Entry e;
  std::string err;
  bool masked = false;
  if (!ipallow::parse(a[3], &e, &err, &masked)) {
    out.printf("  ! %s\n", err.c_str());
    return true;
  }
  if (masked) out.printf("  %s is stored as %s (the range it belongs to)\n", a[3].c_str(), e.str().c_str());
  std::vector<ipallow::Entry> v = allowEntries();
  const auto it = std::find(v.begin(), v.end(), e);
  if (sub == "add") {
    if (it != v.end()) {
      out.printf("  %s is already in the list\n", e.str().c_str());
      return true;
    }
    v.push_back(e);
  } else {
    if (it == v.end()) {
      out.printf("  ! %s isn't in the list\n", e.str().c_str());
      return true;
    }
    v.erase(it);
  }
  if (saveAllow(v, out)) {
    printAllow(out);
    if (v.empty()) out.println("  note: only devices on the drive's setup network can open the admin page now");
  }
  return true;
}

bool cmdIp(const Args &, Out &out) {
  const Status s = status();
  if (s.ip)
    out.printf("  wifi  %s/%d  router %s  dns %s\n", ipText(s.ip).c_str(), __builtin_popcount(s.mask),
               ipText(s.gw).c_str(), ipText(s.dns).c_str());
  else
    out.printf("  wifi  no address (%s)\n", stateName(s.state));
  out.printf("  setup %s/24 (%s)\n", ipText(AP_IP).c_str(), s.apUp ? "on" : "off");
  out.println("  IPv4 only");
  return true;
}

}  // namespace

// ------------------------------------------------------------------ public
const char *stateName(State s) {
  switch (s) {
    case State::SetupAp: return "setup";
    case State::Joining: return "joining";
    case State::Connected: return "connected";
    case State::FallbackAp: return "fallback";
  }
  return "?";
}

Status status() {
  std::lock_guard<std::mutex> l(mtx);
  Status s = st;
  s.timeValid = timeValid();
  return s;
}

std::string statusLine() {
  const Status s = status();
  char b[160];
  switch (s.state) {
    case State::Connected:
      snprintf(b, sizeof b, "wifi: connected \"%s\" %s (%d dBm)", s.ssid.c_str(), ipText(s.ip).c_str(), s.rssi);
      break;
    case State::Joining: snprintf(b, sizeof b, "wifi: joining \"%s\"", s.ssid.c_str()); break;
    case State::FallbackAp:
      snprintf(b, sizeof b, "wifi: can't join \"%s\" (%s), retrying", s.ssid.c_str(), s.lastError.c_str());
      break;
    case State::SetupAp:
      snprintf(b, sizeof b, "wifi: %s", s.ssid.empty() ? "no network saved" : "setup mode (saved network kept)");
      break;
  }
  std::string line = b;
  if (s.apUp)
    line += "  ap: on \"" + s.apSsid + "\" 1.2.3.4, " + std::to_string(s.apClients) + " device" +
            (s.apClients == 1 ? "" : "s");
  else
    line += "  ap: off";
  return line;
}

std::string clockLine() {
  if (!timeValid()) return "time: not set (set from the internet once the drive is on your Wi-Fi)";
  time_t t = time(nullptr);
  struct tm tm;
  localtime_r(&t, &tm);
  char b[48];
  strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S %Z", &tm);
  return std::string("time: ") + b + " (" + settings::registry().get("time.zone") + ")";
}

void join(const std::string &ssid, const std::string &pass, JoinResult cb) {
  JoinResult old;
  {
    std::lock_guard<std::mutex> l(mtx);
    old = std::move(pendingCb);
    pendingCb = std::move(cb);
  }
  if (old) old(false, 0, "Replaced by a newer join");
  quietSettings++;
  settings::registry().set("wifi.ssid", ssid);
  settings::registry().set("wifi.pass", pass);
  quietSettings--;
  post(Msg::Join);
}

void forget() {
  quietSettings++;
  settings::registry().reset("wifi.ssid");
  settings::registry().reset("wifi.pass");
  quietSettings--;
  post(Msg::Forget);
}

void forceSetupAp(bool on) { post(on ? Msg::ApForce : Msg::ApAuto); }

bool scan(std::vector<ScanResult> &out, std::string *err) {
  static std::mutex scanMtx;
  std::lock_guard<std::mutex> l(scanMtx);
  out.clear();
  wifi_scan_config_t c = {};
  const esp_err_t e = esp_wifi_scan_start(&c, true);
  if (e != ESP_OK) {
    if (err)
      *err = e == ESP_ERR_WIFI_STATE ? "The drive is busy connecting to Wi-Fi. Try again in a few seconds."
                                     : std::string("Wi-Fi scan failed (") + esp_err_to_name(e) + ").";
    return false;
  }
  uint16_t n = 0;
  esp_wifi_scan_get_ap_num(&n);
  std::vector<wifi_ap_record_t> recs(n);
  if (n && esp_wifi_scan_get_ap_records(&n, recs.data()) != ESP_OK) n = 0;
  recs.resize(n);
  for (const wifi_ap_record_t &r : recs) {
    const std::string ssid((const char *)r.ssid, strnlen((const char *)r.ssid, sizeof r.ssid));
    if (ssid.empty()) continue;  // hidden
    auto it = std::find_if(out.begin(), out.end(), [&](const ScanResult &x) { return x.ssid == ssid; });
    if (it == out.end()) {
      out.push_back({ssid, r.rssi, r.authmode != WIFI_AUTH_OPEN, r.primary});
    } else if (r.rssi > it->rssi) {
      it->rssi = r.rssi;
      it->channel = r.primary;
    }
  }
  std::sort(out.begin(), out.end(), [](const ScanResult &a, const ScanResult &b) { return a.rssi > b.rssi; });
  return true;
}

bool timeValid() {
  time_t t = time(nullptr);
  struct tm tm;
  gmtime_r(&t, &tm);
  return tm.tm_year + 1900 >= 2026;
}

bool setTimeFromClient(int64_t epochMs) {
  if (timeValid()) return false;
  timeval tv = {(time_t)(epochMs / 1000), (suseconds_t)(epochMs % 1000) * 1000};
  if (settimeofday(&tv, nullptr) != 0 || !timeValid()) return false;
  CONSOLE.println("time: set from the browser's clock");
  return true;
}

void begin() {
  registerSettings();
  settings::Registry &r = settings::registry();
  r.onChange("time.zone", [](const settings::Def &, const std::string &v) { applyZone(v); }, true);
  r.onChange("wifi", [](const settings::Def &d, const std::string &) {
    if (!startsWith(d.key, "wifi.")) return;  // ap.*: below
    if (d.key == "wifi.host") post(Msg::HostChanged);
    else if (quietSettings == 0) post(Msg::Reconfig);  // rejoin with the new settings
  });
  // Every setup-network setting (they live in the wifi group but have keys ap.*).
  for (const char *k : {"ap.ssid", "ap.pass", "ap.mode", "ap.channel"})
    r.onChange(k, [](const settings::Def &, const std::string &) { post(Msg::ApReconfig); });

  console::add({"wifi", "[scan | scantest <s> | join <ssid> [pass] | forget | ap on|off]",
                "Wi-Fi status; scan; join a network (\"quote\" names with spaces); forget it; force the setup network",
                "Wi-Fi status, and joining or leaving your Wi-Fi network.", "network", 0, cmdWifi, redactWifi});
  console::add({"net", "allow [add <range> | remove <range> | reset]",
                "who may open the admin page: list, add or remove a range (192.168.1.0/24), restore the defaults",
                "Which computers and phones can open the admin page.", "network", 0, cmdNet});
  console::add({"ip", "", "the drive's IPv4 addresses", "The drive's network addresses.", "network", 0, cmdIp});

  esp_err_t e = esp_netif_init();
  if (e == ESP_OK) e = esp_event_loop_create_default();
  if (e == ESP_ERR_INVALID_STATE) e = ESP_OK;  // another module made the loop first
  if (e != ESP_OK) {
    CONSOLE.printf("  ! wifi: network stack failed (%s)\n", esp_err_to_name(e));
    return;
  }
  staIf = esp_netif_create_default_wifi_sta();
  apIf = esp_netif_create_default_wifi_ap();
  configureApAddress();
  netdns::begin(AP_IP);

  // The driver's state chatter; our own "wifi:" lines say what matters.
  esp_log_level_set("wifi", ESP_LOG_WARN);
  esp_log_level_set("wifi_init", ESP_LOG_WARN);
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  if ((e = esp_wifi_init(&cfg)) != ESP_OK) {
    CONSOLE.printf("  ! wifi: init failed (%s)\n", esp_err_to_name(e));
    return;
  }
  esp_wifi_set_storage(WIFI_STORAGE_RAM);  // the settings registry keeps the configuration
  esp_wifi_set_ps(WIFI_PS_NONE);           // USB-powered: favour a responsive web page
  esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr);
  esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr);

  queue = xQueueCreate(16, sizeof(Event));
  // Its stack in PSRAM (internal RAM is short): it only calls Wi-Fi, netif and mDNS functions,
  // which pass work to their own tasks; it never maps flash. Internal stack if PSRAM has none.
  if (xTaskCreatePinnedToCoreWithCaps(netTask, "net", 6144, nullptr, 2, nullptr, 1,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
      xTaskCreatePinnedToCore(netTask, "net", 6144, nullptr, 2, nullptr, 1) != pdPASS)
    CONSOLE.printf("  ! wifi: no memory for the network task; Wi-Fi won't connect\n");
}

}  // namespace net
