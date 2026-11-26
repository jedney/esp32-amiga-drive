// console.cpp - see console.h. Also the generic commands: help, set, get, reset, log.
#include "console.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <mutex>

#include "logtee.h"
#include "settings_nvs.h"

namespace console {

namespace {

std::mutex listMtx;     // the command list
std::mutex runMtx;      // one command at a time
std::vector<Command> commands;

bool find(const std::string &name, Command &c) {
  std::lock_guard<std::mutex> l(listMtx);
  for (const Command &x : commands)
    if (name == x.name) {
      c = x;
      return true;
    }
  return false;
}

Args split(const std::string &line) {
  Args a;
  std::string s = trimmed(line);
  const size_t sp = s.find(' ');
  a.rest = sp == std::string::npos ? "" : trimmed(s.substr(sp + 1));
  while (!s.empty()) {
    const size_t p = s.find(' ');
    a.v.push_back(p == std::string::npos ? s : s.substr(0, p));
    s = p == std::string::npos ? "" : trimmed(s.substr(p + 1));
  }
  return a;
}

// ---------------------------------------------------------------- help
bool cmdHelp(const Args &, Out &out) {
  const std::vector<Command> cs = all();
  // The usual groups first, in this order; any others after them, as registered.
  std::vector<std::string> groups = {"drive", "storage", "network", "settings", "system", "diagnostics"};
  for (const Command &c : cs)
    if (std::find(groups.begin(), groups.end(), c.group) == groups.end()) groups.push_back(c.group);
  for (const std::string &g : groups) {
    if (std::none_of(cs.begin(), cs.end(), [&](const Command &c) { return g == c.group; })) continue;
    out.printf("%s\n", g.c_str());
    for (const Command &c : cs) {
      if (g != c.group) continue;
      std::string head = c.name;
      if (*c.usage) head += std::string(" ") + c.usage;
      out.printf("  %-24s %s\n", head.c_str(), c.help);
    }
  }
  return true;
}

// ---------------------------------------------------------------- settings
using settings::Def;
using settings::Type;

std::string shown(const Def &d, const std::string &v) {
  switch (d.type) {
    case Type::Secret: return v.empty() ? "not set" : "set";
    case Type::Int: return d.unit.empty() ? v : v + (d.unit == "%" ? "" : " ") + d.unit;
    case Type::StringList: {
      std::string s;
      for (char c : v) s += c == '\n' ? std::string(", ") : std::string(1, c);
      return s.empty() ? "(none)" : s;
    }
    case Type::Text: return std::to_string(v.size()) + " characters";
    default: return v.empty() ? "(empty)" : v;
  }
}

void printSetting(Out &out, const Def &d, const std::string &v) {
  std::string note;
  if (d.session) note = "  (until restart)";
  else if (d.restart) note = "  (needs a restart)";
  out.printf("  %-16s %-18s %s%s\n", d.key.c_str(), shown(d, v).c_str(), d.label.c_str(), note.c_str());
}

bool cmdGet(const Args &a, Out &out) {
  settings::Registry &r = settings::registry();
  const std::string what = a[1];
  if (const Def *d = r.def(what)) {  // one setting, in full
    const std::string v = r.get(what);
    out.printf("%s = %s", d->key.c_str(), shown(*d, v).c_str());
    if (d->type != Type::Secret) out.printf("  (default %s)", shown(*d, d->def).c_str());
    out.printf("\n  %s: %s\n", d->label.c_str(), d->tip.c_str());
    if (d->type == Type::Int) {
      out.printf("  %lld to %s", (long long)d->min, shown(*d, std::to_string(d->max)).c_str());
      if (d->step > 1) out.printf(", in steps of %lld", (long long)d->step);
      out.println();
    } else if (d->type == Type::Enum) {
      out.print("  one of:");
      for (const settings::Option &o : d->options) out.printf(" %s", o.value.c_str());
      out.println();
    } else if (d->type == Type::Bool) {
      out.println("  on or off");
    }
    if (d->session) out.println("  not saved: back to the default after a restart");
    if (d->restart) out.println("  takes effect after a restart");
    return true;
  }
  bool any = false;
  std::string group;
  for (const Def &d : r.defs()) {
    if (!what.empty() && d.group != what) continue;
    if (d.group != group) {
      group = d.group;
      std::string title;
      for (const settings::Group &g : r.groups())
        if (g.id == group) title = g.title;
      out.printf("%s%s%s\n", group.c_str(), title.empty() ? "" : "  ", title.c_str());
    }
    printSetting(out, d, r.get(d.key));
    any = true;
  }
  if (!any) out.printf("  ! no setting or group '%s' (type 'get' for the list)\n", what.c_str());
  if (r.restartNeeded()) out.println("  (a changed setting takes effect after a restart)");
  return true;
}

bool cmdSet(const Args &a, Out &out) {
  if (a.size() < 3) return false;
  const std::string key = a[1];
  const std::string value = trimmed(a.rest.substr(key.size()));
  settings::Registry &r = settings::registry();
  std::string err;
  if (!r.set(key, value, &err)) {
    out.printf("  ! %s\n", err.c_str());
    return true;
  }
  const Def *d = r.def(key);
  printSetting(out, *d, r.get(key));
  return true;
}

// `set <secret key> <value>`: the value masked.
std::string redactSet(const Args &a) {
  const Def *d = settings::registry().def(a[1]);
  if (!d || d->type != Type::Secret || a.size() < 3) return "";
  return a[0] + " " + a[1] + " ********";
}

bool cmdReset(const Args &a, Out &out) {
  if (a.size() < 2) return false;
  settings::Registry &r = settings::registry();
  std::string err;
  if (!r.reset(a[1], &err)) {
    out.printf("  ! %s\n", err.c_str());
    return true;
  }
  printSetting(out, *r.def(a[1]), r.get(a[1]));
  return true;
}

// ---------------------------------------------------------------- log
bool cmdLog(const Args &a, Out &out) {
  int n = a.size() > 1 ? atoi(a[1].c_str()) : 20;
  if (n <= 0) return false;
  if (n > 1000) n = 1000;
  bool gap = false;
  // Copied out first (the callback runs with the ring locked).
  const std::vector<std::string> lines = logtee::tail((size_t)n, &gap);
  logtee::Quiet quiet;
  if (gap) out.println("  (older lines have been dropped from the log)");
  for (const std::string &l : lines) out.printf("%s\n", l.c_str());
  return true;
}

}  // namespace

const std::string &Args::operator[](size_t i) const {
  static const std::string none;
  return i < v.size() ? v[i] : none;
}

void add(const Command &c) {
  std::lock_guard<std::mutex> l(listMtx);
  for (Command &x : commands)
    if (!strcmp(x.name, c.name)) {
      x = c;
      return;
    }
  commands.push_back(c);
}

std::vector<Command> all() {
  std::lock_guard<std::mutex> l(listMtx);
  return commands;
}

std::string redacted(const std::string &line) {
  const Args a = split(line);
  Command c;
  if (a.v.empty() || !find(a[0], c) || !c.redact) return line;
  const std::string r = c.redact(a);
  return r.empty() ? line : r;
}

bool run(const std::string &line, Out &out) {
  const Args a = split(line);
  if (a.v.empty()) return true;
  std::lock_guard<std::mutex> l(runMtx);
  Command c;
  if (!find(a[0] == "?" ? "help" : a[0], c)) {
    out.println("? (type help)");
    return false;
  }
  setCapture(&out);
  const bool ok = c.fn(a, out);
  setCapture(nullptr);
  if (!ok) out.printf("? usage: %s%s%s\n", c.name, *c.usage ? " " : "", c.usage);
  return true;
}

void begin() {
  add({"help", "", "this list (also ?)", "List every console command.", "system", 0, cmdHelp});
  add({"get", "[key|group]", "show settings: all, one group, or one in full",
       "Show the drive's settings and their values.", "settings", 0, cmdGet});
  add({"set", "<key> <value>", "change a setting (saved unless marked 'until restart')",
       "Change a setting. Most are saved and kept after a restart.", "settings", 0, cmdSet, redactSet});
  add({"reset", "<key>", "put a setting back to its default", "Put one setting back to its default value.",
       "settings", 0, cmdReset});
  add({"log", "[n]", "the last n lines (default 20) of the log: console, [evt] and system lines",
       "Recent messages from the drive.", "system", 0, cmdLog});
}

}  // namespace console
