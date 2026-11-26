// console.h - the console command registry. A command is declared once, with its usage, a
// one-line help text and a plain-language tip, and runs from the UART console or the web.
// Modules register their own commands in their begin(). `help` is generated from the registry.
// The output sink, console::Out, is declared in app.h (CONSOLE is one).
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

#include "app.h"

namespace console {

enum Flag : uint8_t {
  WEB = 1,     // offer it as an action in the web UI
  DANGER = 2,  // ask before running it (it deletes or overwrites something)
  SLOW = 4,    // may take seconds: the web runs it in a worker
};

// The command line, split on spaces. v[0] is the command word; operator[] gives "" past the end.
struct Args {
  std::vector<std::string> v;
  std::string rest;  // everything after the command word, trimmed (set names may contain spaces)
  size_t size() const { return v.size(); }
  const std::string &operator[](size_t i) const;
};

struct Command {
  const char *name;
  const char *usage;  // arguments, e.g. "<set>"; "" for none
  const char *help;   // the one-line console text
  const char *tip;    // plain language, for the web UI
  const char *group;  // "drive", "storage", "settings", "system", "diagnostics", ...
  uint8_t flags;      // Flag bits
  // Returns false when the arguments are wrong: run() then prints the usage.
  bool (*fn)(const Args &args, Out &out);
  // Optional: the line as it may be echoed and logged, with secrets masked; "" = unchanged.
  std::string (*redact)(const Args &args) = nullptr;
};

// Registers help, set, get, reset and log.
void begin();

// Adds a command (or replaces one with the same name).
void add(const Command &c);

// Runs one command line, writing to `out`. Serialised: one command at a time. Returns false for
// an unknown command (after printing "? (type help)"); an empty line does nothing.
// While it runs, whatever the command's task prints to CONSOLE also goes to `out`.
bool run(const std::string &line, Out &out);

// The line as it may be echoed or logged: secrets masked (`set <secret> ...`, `wifi join`).
std::string redacted(const std::string &line);

// Every command, in registration order.
std::vector<Command> all();

// For run(): see the Console notes in app.h (defined in uart_console.cpp).
void setCapture(Out *out);

}  // namespace console
