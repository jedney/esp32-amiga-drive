// Host unit tests for lib/Settings: defaults, validation messages, session settings, secrets,
// the restart flag, the store round trip, JSON in and out, key length, callback order.
// Run:  pio test -e native
#include <unity.h>

#include <ArduinoJson.h>

#include <map>
#include <string>
#include <vector>

#include "JsonAlloc.h"
#include "Settings.h"

using namespace settings;

void setUp() {}
void tearDown() {}

struct MapStore : Store {
  std::map<std::string, std::string> m;
  int saves = 0;
  bool fail = false;
  bool load(const std::string &k, std::string &v) override {
    auto it = m.find(k);
    if (it == m.end()) return false;
    v = it->second;
    return true;
  }
  bool save(const std::string &k, const std::string &v) override {
    if (fail) return false;
    saves++;
    m[k] = v;
    return true;
  }
  bool erase(const std::string &k) override {
    m.erase(k);
    return true;
  }
};

static Def gapDef() {
  Def d;
  d.key = "drive.gapMs";
  d.label = "Eject gap";
  d.tip = "How long the drive stays empty between disks.";
  d.type = Type::Int;
  d.def = "1500";
  d.min = 300;
  d.max = 10000;
  d.unit = "ms";
  return d;
}

static Def boolDef(const char *key, const char *def, bool session = false) {
  Def d;
  d.key = key;
  d.label = key;
  d.tip = "A switch.";
  d.type = Type::Bool;
  d.def = def;
  d.session = session;
  return d;
}

static Def traceDef() {
  Def d;
  d.key = "log.trace";
  d.label = "Trace";
  d.tip = "What goes in the log.";
  d.type = Type::Enum;
  d.def = "off";
  d.options = {{"off", "Off", ""}, {"on", "On", ""}, {"all", "All", ""}};
  return d;
}

static Def secretDef() {
  Def d;
  d.key = "label.apiKey";
  d.label = "OpenAI API key";
  d.tip = "Your OpenAI key.";
  d.type = Type::Secret;
  d.maxLen = 200;
  return d;
}

static Def listDef() {
  Def d;
  d.key = "net.allow";
  d.label = "Allowed addresses";
  d.tip = "Who can open the page.";
  d.type = Type::StringList;
  d.def = "10.0.0.0/8\n192.168.0.0/16";
  d.maxLen = 18;
  d.pattern = "0-9./";
  return d;
}

static void test_defaults() {
  Registry r;
  TEST_ASSERT_TRUE(r.add(gapDef()));
  TEST_ASSERT_TRUE(r.add(boolDef("drive.jitter", "off", true)));
  TEST_ASSERT_TRUE(r.add(traceDef()));
  TEST_ASSERT_EQUAL_STRING("1500", r.get("drive.gapMs").c_str());
  TEST_ASSERT_EQUAL_INT64(1500, r.getInt("drive.gapMs"));
  TEST_ASSERT_FALSE(r.getBool("drive.jitter"));
  TEST_ASSERT_EQUAL_STRING("off", r.get("log.trace").c_str());
  TEST_ASSERT_TRUE(r.isDefault("drive.gapMs"));
  TEST_ASSERT_EQUAL_STRING("drive", r.def("drive.gapMs")->group.c_str());  // from the key
  TEST_ASSERT_EQUAL_STRING("", r.get("no.such").c_str());
}

static void test_validation_messages() {
  Registry r;
  r.add(gapDef());
  r.add(boolDef("drive.jitter", "off"));
  r.add(traceDef());
  Def s;
  s.key = "net.host";
  s.label = "Host name";
  s.tip = "The drive's name.";
  s.type = Type::String;
  s.def = "amiga";
  s.maxLen = 8;
  s.pattern = "a-z0-9\\-";
  TEST_ASSERT_TRUE(r.add(s));

  std::string err;
  TEST_ASSERT_FALSE(r.set("drive.gapMs", "50", &err));
  TEST_ASSERT_EQUAL_STRING("Eject gap must be between 300 and 10000 ms.", err.c_str());
  TEST_ASSERT_FALSE(r.set("drive.gapMs", "fast", &err));
  TEST_ASSERT_EQUAL_STRING("Eject gap must be between 300 and 10000 ms.", err.c_str());
  TEST_ASSERT_EQUAL_STRING("1500", r.get("drive.gapMs").c_str());  // unchanged
  TEST_ASSERT_TRUE(r.set("drive.gapMs", " 2500 ", &err));
  TEST_ASSERT_EQUAL_STRING("2500", r.get("drive.gapMs").c_str());

  TEST_ASSERT_FALSE(r.set("drive.jitter", "maybe", &err));
  TEST_ASSERT_EQUAL_STRING("drive.jitter must be on or off.", err.c_str());
  TEST_ASSERT_TRUE(r.set("drive.jitter", "TRUE", &err));
  TEST_ASSERT_EQUAL_STRING("on", r.get("drive.jitter").c_str());

  TEST_ASSERT_FALSE(r.set("log.trace", "loud", &err));
  TEST_ASSERT_EQUAL_STRING("Trace must be one of: off, on, all.", err.c_str());
  TEST_ASSERT_TRUE(r.set("log.trace", "ALL", &err));
  TEST_ASSERT_EQUAL_STRING("all", r.get("log.trace").c_str());

  TEST_ASSERT_FALSE(r.set("net.host", "toolongname", &err));
  TEST_ASSERT_EQUAL_STRING("Host name can be at most 8 characters long.", err.c_str());
  TEST_ASSERT_FALSE(r.set("net.host", "My_Amiga", &err));
  TEST_ASSERT_EQUAL_STRING("Host name can't contain 'M'.", err.c_str());
  TEST_ASSERT_TRUE(r.set("net.host", "a500-df0", &err));

  TEST_ASSERT_FALSE(r.set("drive.nothing", "1", &err));
  TEST_ASSERT_EQUAL_STRING("There is no setting called 'drive.nothing'.", err.c_str());

  Def stepped = gapDef();
  stepped.key = "drive.stepMs";
  stepped.step = 100;
  r.add(stepped);
  TEST_ASSERT_FALSE(r.set("drive.stepMs", "350", &err));
  TEST_ASSERT_EQUAL_STRING("Eject gap must go up in steps of 100 ms.", err.c_str());
  TEST_ASSERT_TRUE(r.set("drive.stepMs", "400", &err));
}

static void test_session_not_saved() {
  MapStore st;
  Registry r(&st);
  r.add(boolDef("drive.jitter", "off", true));
  TEST_ASSERT_TRUE(r.set("drive.jitter", "on"));
  TEST_ASSERT_TRUE(r.getBool("drive.jitter"));
  TEST_ASSERT_EQUAL(0, st.m.size());
  // A stored value for a session setting (e.g. from an older firmware) is ignored.
  st.m["drive.jitter"] = "on";
  Registry r2(&st);
  r2.add(boolDef("drive.jitter", "off", true));
  TEST_ASSERT_FALSE(r2.getBool("drive.jitter"));
}

static void test_secret_masking() {
  MapStore st;
  Registry r(&st);
  r.add(secretDef());
  TEST_ASSERT_FALSE(r.isSet("label.apiKey"));
  TEST_ASSERT_TRUE(r.set("label.apiKey", "sk-very-secret"));
  TEST_ASSERT_TRUE(r.isSet("label.apiKey"));
  TEST_ASSERT_EQUAL_STRING("sk-very-secret", r.get("label.apiKey").c_str());  // for the module

  std::string j = r.toJson();
  TEST_ASSERT_TRUE(j.find("sk-very-secret") == std::string::npos);
  JsonDocument doc;
  deserializeJson(doc, j);
  TEST_ASSERT_TRUE(doc["settings"][0]["value"]["set"].as<bool>());

  TEST_ASSERT_TRUE(r.toJson(true).find("sk-very-secret") != std::string::npos);

  // Restoring a masked backup leaves the secret alone.
  Report rep = r.fromJson(R"({"label.apiKey":{"set":true}})");
  TEST_ASSERT_TRUE(rep.ok());
  TEST_ASSERT_EQUAL_STRING("sk-very-secret", r.get("label.apiKey").c_str());

  // Setting it empty clears it, and removes it from the store.
  TEST_ASSERT_TRUE(r.set("label.apiKey", ""));
  TEST_ASSERT_FALSE(r.isSet("label.apiKey"));
  TEST_ASSERT_EQUAL(0, st.m.count("label.apiKey"));
  doc.clear();
  deserializeJson(doc, r.toJson());
  TEST_ASSERT_FALSE(doc["settings"][0]["value"]["set"].as<bool>());
}

static void test_restart_flag() {
  Registry r;
  Def d = boolDef("net.wifi", "on");
  d.restart = true;
  r.add(d);
  r.add(gapDef());
  r.set("drive.gapMs", "2000");
  TEST_ASSERT_FALSE(r.restartNeeded());
  r.set("net.wifi", "on");  // unchanged
  TEST_ASSERT_FALSE(r.restartNeeded());
  r.set("net.wifi", "off");
  TEST_ASSERT_TRUE(r.restartNeeded());
  TEST_ASSERT_TRUE(r.toJson().find("\"restartNeeded\":true") != std::string::npos);
}

static void test_store_round_trip() {
  MapStore st;
  {
    Registry r(&st);
    r.add(gapDef());
    r.add(listDef());
    r.add(traceDef());
    TEST_ASSERT_TRUE(r.set("drive.gapMs", "2500"));
    TEST_ASSERT_TRUE(r.set("net.allow", "10.0.0.0/8, 172.16.0.0/12"));
    TEST_ASSERT_TRUE(r.set("log.trace", "on"));
    TEST_ASSERT_EQUAL_STRING("10.0.0.0/8\n172.16.0.0/12", st.m["net.allow"].c_str());
  }
  {
    Registry r(&st);  // "after a restart"
    r.add(gapDef());
    r.add(listDef());
    r.add(traceDef());
    TEST_ASSERT_EQUAL_INT64(2500, r.getInt("drive.gapMs"));
    std::vector<std::string> l = r.getList("net.allow");
    TEST_ASSERT_EQUAL(2, l.size());
    TEST_ASSERT_EQUAL_STRING("172.16.0.0/12", l[1].c_str());
    TEST_ASSERT_EQUAL_STRING("on", r.get("log.trace").c_str());
    // reset: back to the default and gone from the store
    TEST_ASSERT_TRUE(r.reset("drive.gapMs"));
    TEST_ASSERT_EQUAL_INT64(1500, r.getInt("drive.gapMs"));
    TEST_ASSERT_EQUAL(0, st.m.count("drive.gapMs"));
  }
  {
    st.m["drive.gapMs"] = "99999";  // out of range (e.g. the range changed): the default wins
    Registry r(&st);
    r.add(gapDef());
    TEST_ASSERT_EQUAL_INT64(1500, r.getInt("drive.gapMs"));
  }
  {
    MapStore bad;
    Registry r(&bad);
    r.add(gapDef());
    bad.fail = true;
    std::string err;
    TEST_ASSERT_FALSE(r.set("drive.gapMs", "2000", &err));
    TEST_ASSERT_EQUAL_STRING("Couldn't save Eject gap (storage error).", err.c_str());
    TEST_ASSERT_EQUAL_INT64(1500, r.getInt("drive.gapMs"));
  }
  {
    MapStore s2;
    Registry r(&s2);
    r.add(gapDef());
    r.set("drive.gapMs", "1500");  // unchanged: no flash write
    TEST_ASSERT_EQUAL(0, s2.saves);
  }
}

static void test_from_json() {
  Registry r;
  r.add(gapDef());
  r.add(boolDef("sound.mute", "off"));
  r.add(listDef());
  r.add(traceDef());
  Report rep = r.fromJson(
      R"({"drive.gapMs":3000,"sound.mute":true,"bogus.key":1,"net.allow":["192.168.1.0/24"],)"
      R"("log.trace":"loud"})");
  TEST_ASSERT_EQUAL(3, rep.applied.size());
  TEST_ASSERT_EQUAL(1, rep.unknown.size());
  TEST_ASSERT_EQUAL_STRING("bogus.key", rep.unknown[0].c_str());
  TEST_ASSERT_EQUAL(1, rep.errors.size());
  TEST_ASSERT_EQUAL_STRING("log.trace: Trace must be one of: off, on, all.", rep.errors[0].c_str());
  TEST_ASSERT_FALSE(rep.ok());
  TEST_ASSERT_EQUAL_INT64(3000, r.getInt("drive.gapMs"));
  TEST_ASSERT_TRUE(r.getBool("sound.mute"));
  TEST_ASSERT_EQUAL_STRING("192.168.1.0/24", r.get("net.allow").c_str());
  // null = reset
  rep = r.fromJson(R"({"drive.gapMs":null})");
  TEST_ASSERT_TRUE(rep.ok());
  TEST_ASSERT_EQUAL_INT64(1500, r.getInt("drive.gapMs"));
  // not an object
  rep = r.fromJson("[1,2]");
  TEST_ASSERT_FALSE(rep.ok());
}

static void test_from_json_all_or_nothing() {
  Registry r;
  r.add(gapDef());
  r.add(boolDef("sound.mute", "off"));
  r.add(traceDef());
  // One bad value: nothing changes, and each problem is reported by key.
  Report rep = r.fromJson(R"({"drive.gapMs":3000,"sound.mute":true,"log.trace":"loud","drive.gapMs2":1})", true);
  TEST_ASSERT_FALSE(rep.ok());
  TEST_ASSERT_EQUAL(0, rep.applied.size());
  TEST_ASSERT_EQUAL(2, rep.invalid.size());
  TEST_ASSERT_EQUAL_STRING("log.trace", rep.invalid[0].first.c_str());
  TEST_ASSERT_EQUAL_STRING("Trace must be one of: off, on, all.", rep.invalid[0].second.c_str());
  TEST_ASSERT_EQUAL_STRING("drive.gapMs2", rep.invalid[1].first.c_str());
  TEST_ASSERT_EQUAL_INT64(1500, r.getInt("drive.gapMs"));
  TEST_ASSERT_FALSE(r.getBool("sound.mute"));
  rep = r.fromJson(R"({"drive.gapMs":50})", true);
  TEST_ASSERT_EQUAL_STRING("Eject gap must be between 300 and 10000 ms.", rep.invalid[0].second.c_str());
  rep = r.fromJson(R"({"sound.mute":[1]})", true);
  TEST_ASSERT_FALSE(rep.ok());
  // All good: all applied.
  rep = r.fromJson(R"({"drive.gapMs":3000,"sound.mute":true,"log.trace":null})", true);
  TEST_ASSERT_TRUE(rep.ok());
  TEST_ASSERT_EQUAL(3, rep.applied.size());
  TEST_ASSERT_EQUAL_INT64(3000, r.getInt("drive.gapMs"));
  TEST_ASSERT_TRUE(r.getBool("sound.mute"));
}

static void test_to_json_schema() {
  Registry r;
  r.addGroup({"drive", "Drive", "How the drive behaves.", "disk", 1});
  r.addGroup({"log", "Log", "What goes in the log.", "", 0});
  r.add(gapDef());
  r.add(traceDef());
  JsonDocument doc;
  TEST_ASSERT_FALSE(deserializeJson(doc, r.toJson()));
  TEST_ASSERT_EQUAL_STRING("log", doc["groups"][0]["id"]);  // by order
  JsonObject t = doc["settings"][0];  // the log group comes first
  TEST_ASSERT_EQUAL_STRING("log.trace", t["key"]);
  TEST_ASSERT_EQUAL_STRING("enum", t["type"]);
  TEST_ASSERT_EQUAL(3, t["options"].size());
  JsonObject g = doc["settings"][1];
  TEST_ASSERT_EQUAL_STRING("Eject gap", g["label"]);
  TEST_ASSERT_EQUAL(1500, g["value"].as<int>());
  TEST_ASSERT_EQUAL(1500, g["default"].as<int>());
  TEST_ASSERT_EQUAL(300, g["min"].as<int>());
  TEST_ASSERT_EQUAL(10000, g["max"].as<int>());
  TEST_ASSERT_EQUAL_STRING("ms", g["unit"]);
}

// The firmware puts JSON documents in PSRAM through jsonalloc::set (lib/JsonAlloc): the
// registry's toJson and fromJson must use that allocator, and free all they take.
struct CountingAllocator : ArduinoJson::Allocator {
  int allocs = 0, frees = 0, live = 0;
  void *allocate(size_t n) override {
    allocs++;
    live++;
    return malloc(n);
  }
  void deallocate(void *p) override {
    frees++;
    live--;
    free(p);
  }
  void *reallocate(void *p, size_t n) override {
    if (!p) allocs++, live++;
    return realloc(p, n);
  }
};

static void test_json_uses_set_allocator() {
  Registry r;
  r.addGroup({"drive", "Drive", "How the drive behaves.", "disk", 1});
  r.add(gapDef());
  CountingAllocator a;
  jsonalloc::set(&a);
  std::string json = r.toJsonDoc();  // toJson writes its text directly: no document
  Report rep = r.fromJson(R"({"drive.gapMs": 2500})");
  jsonalloc::set(nullptr);
  TEST_ASSERT_FALSE(json.empty());
  TEST_ASSERT_TRUE(rep.ok());
  TEST_ASSERT_GREATER_THAN(1, a.allocs);  // both documents
  TEST_ASSERT_EQUAL(0, a.live);
  TEST_ASSERT_EQUAL_PTR(ArduinoJson::detail::DefaultAllocator::instance(), jsonalloc::get());
}

static void test_key_length() {
  Registry r;
  std::string err;
  TEST_ASSERT_TRUE(r.add(boolDef("abcdefg.ijklmno", "off"), &err));  // 15 characters
  TEST_ASSERT_FALSE(r.add(boolDef("abcdefg.ijklmnop", "off"), &err));  // 16
  TEST_ASSERT_TRUE(err.find("1 to 15 characters") != std::string::npos);
  TEST_ASSERT_FALSE(r.add(boolDef("nogroup", "off"), &err));
  TEST_ASSERT_FALSE(r.add(boolDef("abcdefg.ijklmno", "off"), &err));  // duplicate
  TEST_ASSERT_FALSE(r.add(boolDef("drive.bad", "perhaps"), &err));  // bad default
  TEST_ASSERT_FALSE(r.has("drive.bad"));
}

// The web UI shows every setting's label and tip, so a definition without them is refused, and
// every refusal is kept for the firmware's boot check.
static void test_tip_required_and_rejections_listed() {
  Registry r;
  std::string err;
  TEST_ASSERT_TRUE(r.rejected().empty());
  Def d = boolDef("sound.beep", "off");
  d.tip = "";
  TEST_ASSERT_FALSE(r.add(d, &err));
  TEST_ASSERT_TRUE(err.find("tip") != std::string::npos);
  d = boolDef("sound.beep", "off");
  d.label = nullptr;  // refused like an empty one
  TEST_ASSERT_FALSE(r.add(d));
  TEST_ASSERT_FALSE(r.has("sound.beep"));
  TEST_ASSERT_FALSE(r.addGroup({"sound", "Sound", "", "speaker", 1}));
  TEST_ASSERT_TRUE(r.addGroup({"sound", "Sound", "The drive's sounds.", "speaker", 1}));
  TEST_ASSERT_TRUE(r.add(boolDef("sound.beep", "off")));
  TEST_ASSERT_FALSE(r.add(boolDef("sound.beep", "off")));  // duplicate (refused with the lock held)
  const auto rej = r.rejected();
  TEST_ASSERT_EQUAL(4, rej.size());
  TEST_ASSERT_TRUE(rej[2].find("group sound") == 0);
  TEST_ASSERT_TRUE(rej[3].find("already registered") != std::string::npos);
}

static void test_callbacks_after_save() {
  MapStore st;
  Registry r(&st);
  r.add(gapDef());
  r.add(boolDef("drive.forceWp", "off", true));
  std::vector<std::string> calls;
  r.onChange("drive.gapMs", [&](const Def &d, const std::string &v) {
    // The value is already stored and readable when the callback runs (and the lock is free).
    TEST_ASSERT_EQUAL_STRING(v.c_str(), st.m[d.key].c_str());
    TEST_ASSERT_EQUAL_STRING(v.c_str(), r.get(d.key).c_str());
    calls.push_back("key:" + v);
  });
  r.onChange("drive", [&](const Def &d, const std::string &v) { calls.push_back("group:" + d.key + "=" + v); });
  r.set("drive.gapMs", "2000");
  r.set("drive.gapMs", "2000");     // unchanged: no callbacks
  r.set("drive.gapMs", "1", nullptr);  // invalid: no callbacks
  r.set("drive.forceWp", "on");
  TEST_ASSERT_EQUAL(3, calls.size());
  TEST_ASSERT_EQUAL_STRING("key:2000", calls[0].c_str());
  TEST_ASSERT_EQUAL_STRING("group:drive.gapMs=2000", calls[1].c_str());
  TEST_ASSERT_EQUAL_STRING("group:drive.forceWp=on", calls[2].c_str());

  int now = 0;
  r.onChange("drive.gapMs", [&](const Def &, const std::string &v) { now = atoi(v.c_str()); }, true);
  TEST_ASSERT_EQUAL(2000, now);  // ran once at registration

  int any = 0;
  r.onChange("*", [&](const Def &, const std::string &) { any++; });
  r.set("drive.gapMs", "2500");
  r.set("drive.forceWp", "off");
  TEST_ASSERT_EQUAL(2, any);  // "*": every setting
}

static void test_min_length_and_check() {
  Registry r;
  Def p;
  p.key = "ap.pass";
  p.label = "Setup network password";
  p.tip = "The setup network's password.";
  p.type = Type::String;
  p.def = "retroamigadrive";
  p.minLen = 8;
  p.maxLen = 63;
  TEST_ASSERT_TRUE(r.add(p));
  std::string err;
  TEST_ASSERT_FALSE(r.set("ap.pass", "short", &err));
  TEST_ASSERT_EQUAL_STRING("Setup network password must be at least 8 characters long.", err.c_str());
  TEST_ASSERT_FALSE(r.set("ap.pass", "", &err));  // empty refused too
  TEST_ASSERT_TRUE(r.set("ap.pass", "12345678", &err));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, r.toJson().find("\"minLen\":8"));

  Def s = secretDef();  // a secret may be empty (not set) even with a minimum
  s.minLen = 8;
  TEST_ASSERT_TRUE(r.add(s));
  TEST_ASSERT_FALSE(r.set("label.apiKey", "abc", &err));
  TEST_ASSERT_TRUE(r.set("label.apiKey", "", &err));

  // A check that refuses some values and normalises list items.
  Def l = listDef();
  l.check = [](std::string &v, std::string *e) {
    if (v == "bad") {
      if (e) *e = "'bad' isn't allowed.";
      return false;
    }
    if (v.size() > 2 && v.compare(v.size() - 2, 2, "/x") == 0) v = v.substr(0, v.size() - 2) + "/8";
    return true;
  };
  l.pattern = "";
  TEST_ASSERT_TRUE(r.add(l));
  TEST_ASSERT_FALSE(r.set("net.allow", "10.0.0.0/8, bad", &err));
  TEST_ASSERT_EQUAL_STRING("'bad' isn't allowed.", err.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.0.0/8\n192.168.0.0/16", r.get("net.allow").c_str());  // unchanged
  TEST_ASSERT_TRUE(r.set("net.allow", "10.0.0.0/x, 1.2.0.0/16", &err));
  TEST_ASSERT_EQUAL_STRING("10.0.0.0/8\n1.2.0.0/16", r.get("net.allow").c_str());
}

// Long Text values: kept in big buffers (PSRAM on the drive), read into a caller's buffer, in the JSON.
void test_big_text() {
  MapStore st;
  Registry r(&st);
  Def d;
  d.key = "labels.brief";
  d.label = "Brief";
  d.tip = "The brief.";
  d.type = Type::Text;
  d.def = std::string(3500, 'b');
  d.maxLen = 8000;
  TEST_ASSERT_TRUE(r.add(d));
  std::string out;
  out.reserve(BIG_TEXT);
  r.get("labels.brief", &out);
  TEST_ASSERT_EQUAL(3500, (int)out.size());
  TEST_ASSERT_TRUE(out.capacity() >= BIG_TEXT);
  TEST_ASSERT_TRUE(r.def("labels.brief")->def.capacity() >= BIG_TEXT);
  TEST_ASSERT_TRUE(r.set("labels.brief", "short"));
  r.get("labels.brief", &out);
  TEST_ASSERT_EQUAL_STRING("short", out.c_str());
  r.get("no.such", &out);
  TEST_ASSERT_TRUE(out.empty());
  JsonDoc j;
  TEST_ASSERT_FALSE(deserializeJson(j, r.toJson()));
  TEST_ASSERT_EQUAL_STRING("short", j["settings"][0]["value"] | "");
  TEST_ASSERT_EQUAL(3500, (int)strlen(j["settings"][0]["default"] | ""));
}

// Labels and tips are kept as the caller's pointers, never copied (on the drive: literals), and
// an enum's options live with the registry's nodes, in its allocator.
static void test_text_not_copied() {
  static const char *const LABEL = "A label too long to be kept inside a std::string";
  static const char *const TIP = "A tip too long to be kept inside a std::string.";
  CountingAllocator a;
  jsonalloc::set(&a);
  {
    Registry r;
    Def d = traceDef();
    d.label = LABEL;
    d.tip = TIP;
    d.options = {{"off", LABEL, TIP}, {"on"}};
    r.addGroup({"log", LABEL, TIP, "", 0});
    TEST_ASSERT_TRUE(r.add(d));
    TEST_ASSERT_EQUAL_PTR(LABEL, r.def("log.trace")->label);
    TEST_ASSERT_EQUAL_PTR(TIP, r.def("log.trace")->tip);
    TEST_ASSERT_EQUAL_PTR(TIP, r.def("log.trace")->options[0].tip);
    TEST_ASSERT_EQUAL_PTR(LABEL, r.groups()[0].title);
    const int before = a.live;
    {
      const Options copy = r.def("log.trace")->options;
      TEST_ASSERT_EQUAL(before + 1, a.live);  // the array came from the registry's allocator
    }
    JsonDocument j;
    TEST_ASSERT_FALSE(deserializeJson(j, r.toJson()));
    TEST_ASSERT_EQUAL_STRING(LABEL, j["settings"][0]["label"]);
    TEST_ASSERT_EQUAL_STRING(TIP, j["groups"][0]["tip"]);
    TEST_ASSERT_EQUAL_STRING("on", j["settings"][0]["options"][1]["label"]);  // no label: the value
    TEST_ASSERT_TRUE(j["settings"][0]["options"][1]["tip"].isNull());
  }
  TEST_ASSERT_EQUAL(0, a.live);
  jsonalloc::set(nullptr);
}

// toJson writes the JSON itself; it must be byte for byte what ArduinoJson writes for the same
// settings (toJsonDoc): every type, optional field and character that's escaped (or isn't).
static void test_json_writer_matches_document() {
  for (int pass = 0; pass < 2; pass++) {
    MapStore s;
    s.m["label.apiKey"] = pass ? "sk-\"quoted\"\\" : "";
    s.m["net.allow"] = "10.0.0.0/8\n172.16.0.0/12";
    Registry r(&s);
    r.addGroup({"log", "Log \"and\" trace", "Tabs\tand\nnew lines\\.", "", 5});
    r.addGroup({"drive", "Drive", "How the drive behaves.", "disk", 1});
    r.addGroup({"empty", "Nothing here", "A group with no settings.", "x/y", 1});
    r.add(gapDef());
    r.add(traceDef());
    r.add(secretDef());
    r.add(listDef());
    Def b = boolDef("drive.fast", "on", true);
    b.restart = true;
    b.advanced = true;
    b.order = -3;
    r.add(b);
    Def e;
    e.key = "drive.mode";
    e.label = "Mode \x01\x1f\x7f";
    e.tip = "Bytes: \b\f\r caf\xc3\xa9 \xe2\x80\x94 / done";
    e.type = Type::Enum;
    e.def = "b";
    e.options = {{"a", "", "Tip \"a\""}, {"b", "B", ""}, {"c\\d", "C", ""}};
    e.order = 2;
    r.add(e);
    Def t;
    t.key = "ui.brief";
    t.label = "Brief";
    t.tip = "Text.";
    t.type = Type::Text;
    t.def = "line one\nline \"two\"\t\\end";
    t.maxLen = 5000;
    r.add(t);
    Def str;
    str.key = "ui.name";
    str.label = "Name";
    str.tip = "A name.";
    str.type = Type::String;
    str.def = "retro";
    str.minLen = 2;
    str.pattern = "a-z\"\\";
    r.add(str);
    Def neg;
    neg.key = "ui.offset";
    neg.label = "Offset";
    neg.tip = "Below zero too.";
    neg.type = Type::Int;
    neg.def = "-120";
    neg.min = -9000000000LL;
    neg.max = 9000000000LL;
    neg.step = 10;
    r.add(neg);
    TEST_ASSERT_EQUAL(9, r.defs().size());  // every one accepted
    TEST_ASSERT_TRUE(r.isSet("label.apiKey") == (pass == 1));
    if (pass) r.set("drive.gapMs", "2500");
    if (pass) r.set("drive.fast", "off");  // a restart setting: restartNeeded true
    for (bool secrets : {false, true}) {
      const std::string want = r.toJsonDoc(secrets), got = r.toJson(secrets);
      TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str());
      TEST_ASSERT_EQUAL(want.size(), got.size());
    }
  }
  Registry empty;
  TEST_ASSERT_EQUAL_STRING(empty.toJsonDoc().c_str(), empty.toJson().c_str());
}

// A backup's settings: the values alone, secrets only when asked; restored with fromJson.
static void test_values_json_round_trip() {
  MapStore st;
  Registry a(&st);
  a.add(gapDef());
  a.add(boolDef("snd.mute", "off"));
  a.add(boolDef("test.session", "off", true));
  a.add(secretDef());
  a.add(listDef());
  a.set("drive.gapMs", "2500");
  a.set("snd.mute", "on");
  a.set("test.session", "on");
  a.set("label.apiKey", "sk-secret-value");
  a.set("net.allow", "10.0.0.0/8");
  const std::string plain = a.valuesJson(false), all = a.valuesJson(true);
  TEST_ASSERT_TRUE(plain.find("sk-secret") == std::string::npos);
  TEST_ASSERT_TRUE(plain.find("label.apiKey") == std::string::npos);
  TEST_ASSERT_TRUE(plain.find("test.session") == std::string::npos);
  TEST_ASSERT_TRUE(plain.find("\"drive.gapMs\":2500") != std::string::npos);
  TEST_ASSERT_TRUE(plain.find("\"snd.mute\":true") != std::string::npos);
  TEST_ASSERT_TRUE(plain.find("\"net.allow\":[\"10.0.0.0/8\"]") != std::string::npos);
  TEST_ASSERT_TRUE(all.find("\"label.apiKey\":\"sk-secret-value\"") != std::string::npos);

  MapStore st2;
  Registry b(&st2);
  b.add(gapDef());
  b.add(boolDef("snd.mute", "off"));
  b.add(secretDef());
  b.add(listDef());
  const Report check = b.checkJson(all + "");
  TEST_ASSERT_TRUE(check.ok());
  TEST_ASSERT_EQUAL(4, check.applied.size());
  TEST_ASSERT_EQUAL_STRING("1500", b.get("drive.gapMs").c_str());  // checkJson changes nothing
  const Report r = b.fromJson(all);
  TEST_ASSERT_TRUE(r.ok());
  TEST_ASSERT_EQUAL_STRING("2500", b.get("drive.gapMs").c_str());
  TEST_ASSERT_TRUE(b.getBool("snd.mute"));
  TEST_ASSERT_EQUAL_STRING("sk-secret-value", b.get("label.apiKey").c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.0.0/8", b.get("net.allow").c_str());

  // Unknown keys are listed, not fatal; a bad value is reported.
  const Report c2 = b.checkJson("{\"old.key\":1,\"drive.gapMs\":5}");
  TEST_ASSERT_EQUAL(1, c2.unknown.size());
  TEST_ASSERT_EQUAL(1, c2.errors.size());
  TEST_ASSERT_FALSE(b.checkJson("not json").ok());
}

// ------------------------------------------------------------------ unattend.ini
static Def enumDef() {
  Def d;
  d.key = "wifi.ipMode";
  d.group = "wifi";
  d.label = "Address";
  d.tip = "Automatic or fixed.";
  d.type = Type::Enum;
  d.def = "dhcp";
  d.options = {{"dhcp", "Automatic", "Your router gives it."}, {"static", "Fixed", "Use the address below."}};
  return d;
}
static Def textDef() {
  Def d;
  d.key = "labels.brief";
  d.group = "labels";
  d.label = "Brief";
  d.tip = "What to draw.";
  d.type = Type::Text;
  d.def = "Line one\nLine two";
  d.maxLen = 4000;
  return d;
}
static Def ssidDef() {
  Def d;
  d.key = "wifi.ssid";
  d.group = "wifi";
  d.label = "Network name";
  d.tip = "Your Wi-Fi.";
  d.type = Type::String;
  d.def = "";
  d.maxLen = 32;
  return d;
}
static Def passDef() {
  Def d = secretDef();
  d.key = "wifi.pass";
  d.group = "wifi";
  d.label = "Password";
  return d;
}
static void addIniSettings(Registry &r) {
  r.addGroup({"wifi", "Wi-Fi", "Your network.", "wifi", 40});
  r.addGroup({"drive", "Drive", "How the drive behaves.", "disk", 10});
  r.addGroup({"labels", "Labels", "Label pictures.", "label", 37});
  r.addGroup({"net", "Network access", "Who can open the page.", "shield", 50});
  Def g = gapDef();
  g.group = "drive";
  r.add(g);
  Def m = boolDef("drive.mute", "off");
  m.group = "drive";
  r.add(m);
  Def s = boolDef("drive.sim", "off", true);
  s.group = "drive";
  r.add(s);
  Def k = secretDef();
  k.group = "labels";
  r.add(k);
  r.add(textDef());
  r.add(ssidDef());
  r.add(passDef());
  r.add(enumDef());
  Def l = listDef();
  l.group = "net";
  r.add(l);
}
static size_t at(const std::string &s, const std::string &part) { return s.find(part); }

static void test_ini_generate() {
  MapStore st;
  Registry r(&st);
  addIniSettings(r);
  TEST_ASSERT_TRUE(r.allDefault());
  r.set("drive.gapMs", "2500");
  r.set("wifi.ssid", "My Net");
  r.set("wifi.pass", "hunter2-secret");
  r.set("labels.brief", "A \\ B\nC");
  r.set("net.allow", "10.0.0.0/8\n172.16.0.0/12");
  r.set("drive.sim", "on");  // a session setting: not configuration
  TEST_ASSERT_FALSE(r.allDefault());
  IniOptions o;
  o.header = {"Header line", ""};
  o.eol = "\n";
  const std::string ini = r.toIni(o);
  TEST_ASSERT_EQUAL(0, at(ini, "# Header line\n#\n"));
  TEST_ASSERT_TRUE(at(ini, "hunter2") == std::string::npos);  // never a real secret
  // Secrets first: the set one active, the unset one commented.
  const size_t secrets = at(ini, "[secrets]");
  TEST_ASSERT_TRUE(secrets != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "\nwifi.pass = {PASSWORD}\n") > secrets);
  TEST_ASSERT_TRUE(at(ini, "\n# label.apiKey = {PASSWORD}\n") > secrets);
  // Sections in group order: drive (10), labels (37), wifi (40), net (50), all after [secrets].
  const size_t dr = at(ini, "[drive]"), lb = at(ini, "[labels]"), wf = at(ini, "[wifi]"), nt = at(ini, "[net]");
  TEST_ASSERT_TRUE(secrets < dr && dr < lb && lb < wf && wf < nt);
  // Changed: active, with the default noted; defaults commented; session left out.
  TEST_ASSERT_TRUE(at(ini, "\ndrive.gapMs = 2500\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "# Default: 1500\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "\n# drive.mute = off\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "drive.sim") == std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "\nwifi.ssid = My Net\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "\nlabels.brief = A \\\\ B\\nC\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "\nnet.allow = 10.0.0.0/8, 172.16.0.0/12\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "# Default: (empty)\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "\n# wifi.ipMode = dhcp\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "#   static = Fixed. Use the address below.\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ini, "# wifi.pass: set it in [secrets] at the top.") != std::string::npos);
  // The example: everything commented, no secret active.
  o.example = true;
  const std::string ex = r.toIni(o);
  TEST_ASSERT_TRUE(at(ex, "\n# drive.gapMs = 1500\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ex, "\n# wifi.pass = {PASSWORD}\n") != std::string::npos);
  TEST_ASSERT_TRUE(at(ex, "My Net") == std::string::npos);
  const IniFile pf = parseIni(ex);
  TEST_ASSERT_EQUAL(0, pf.entries.size());  // nothing active
  TEST_ASSERT_EQUAL(0, pf.errors.size());
}

static void test_ini_round_trip() {
  MapStore st;
  Registry a(&st);
  addIniSettings(a);
  a.set("drive.gapMs", "2500");
  a.set("drive.mute", "on");
  a.set("wifi.ssid", " spaced name ");  // a String is trimmed: "spaced name"
  a.set("wifi.pass", "p#ss;w=rd");
  a.set("labels.brief", "Two\nlines \\ here");
  a.set("wifi.ipMode", "static");
  a.set("net.allow", "10.0.0.0/8");
  IniOptions o;
  std::string ini = a.toIni(o);  // CRLF
  // The user fills in the password (with # ; and = in it) and saves with a BOM.
  const size_t p = ini.find("wifi.pass = {PASSWORD}");
  ini.replace(p, strlen("wifi.pass = {PASSWORD}"), "wifi.pass = p#ss;w=rd");
  ini = "\xEF\xBB\xBF" + ini;
  MapStore st2;
  Registry b(&st2);
  addIniSettings(b);
  const IniCheck c = b.checkIni(parseIni(ini));
  for (const std::string &e : c.errors) TEST_MESSAGE(e.c_str());
  TEST_ASSERT_TRUE(c.ok());
  b.applyIni(c);
  for (const char *k : {"drive.gapMs", "drive.mute", "wifi.ssid", "wifi.pass", "labels.brief", "wifi.ipMode", "net.allow"})
    TEST_ASSERT_EQUAL_STRING_MESSAGE(a.get(k).c_str(), b.get(k).c_str(), k);
  TEST_ASSERT_TRUE(b.isDefault("label.apiKey"));  // its line stayed commented
}

static void test_ini_mistakes_change_nothing() {
  MapStore st;
  Registry r(&st);
  addIniSettings(r);
  const std::string text =
      "[secrets]\n"
      "wifi.pass = {PASSWORD}\n"   // 2: not filled in
      "[drive]\n"
      "gapMs = 2000\n"            // 4: a short name in its section: fine
      "drive.gapMs = 3000\n"      // 5: twice
      "drive.nope = 1\n"          // 6: unknown
      "drive.mute = maybe\n"      // 7: invalid
      "drive.sim = on\n"          // 8: session
      "just words\n"              // 9: not a setting
      "[wifi]\n"
      "ssid = \"  Quoted  \"\n";  // 11: fine
  const IniFile f = parseIni(text);
  TEST_ASSERT_EQUAL(1, f.errors.size());
  TEST_ASSERT_TRUE(f.errors[0].find("line 9:") == 0);
  const IniCheck c = r.checkIni(f);
  TEST_ASSERT_FALSE(c.ok());
  TEST_ASSERT_EQUAL(0, c.values.size());  // all or nothing
  std::string all;
  for (const std::string &e : c.errors) all += e + "|";
  for (const char *want : {"line 2: wifi.pass still says {PASSWORD}", "line 5: drive.gapMs is set twice",
                           "line 6: there's no setting called 'drive.nope'", "line 7: drive.mute must be on or off",
                           "line 8: drive.sim lasts only until a restart", "line 9:"})
    TEST_ASSERT_TRUE_MESSAGE(all.find(want) != std::string::npos, want);
  TEST_ASSERT_EQUAL(0, r.applyIni(c).size());
  TEST_ASSERT_TRUE(r.allDefault());
  // The fine part alone applies, the quotes keeping the inner spaces (a String is trimmed).
  const IniCheck ok = r.checkIni(parseIni("[drive]\ngapMs = 2000\n[wifi]\nssid = \"  Quoted  \"\r\n"));
  TEST_ASSERT_TRUE(ok.ok());
  TEST_ASSERT_EQUAL(2, r.applyIni(ok).size());
  TEST_ASSERT_EQUAL_STRING("2000", r.get("drive.gapMs").c_str());
  TEST_ASSERT_EQUAL_STRING("Quoted", r.get("wifi.ssid").c_str());
  TEST_ASSERT_FALSE(r.allDefault());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_ini_generate);
  RUN_TEST(test_ini_round_trip);
  RUN_TEST(test_ini_mistakes_change_nothing);
  RUN_TEST(test_values_json_round_trip);
  RUN_TEST(test_big_text);
  RUN_TEST(test_defaults);
  RUN_TEST(test_validation_messages);
  RUN_TEST(test_session_not_saved);
  RUN_TEST(test_secret_masking);
  RUN_TEST(test_restart_flag);
  RUN_TEST(test_store_round_trip);
  RUN_TEST(test_from_json);
  RUN_TEST(test_from_json_all_or_nothing);
  RUN_TEST(test_to_json_schema);
  RUN_TEST(test_json_uses_set_allocator);
  RUN_TEST(test_key_length);
  RUN_TEST(test_tip_required_and_rejections_listed);
  RUN_TEST(test_callbacks_after_save);
  RUN_TEST(test_min_length_and_check);
  RUN_TEST(test_text_not_copied);
  RUN_TEST(test_json_writer_matches_document);
  return UNITY_END();
}
