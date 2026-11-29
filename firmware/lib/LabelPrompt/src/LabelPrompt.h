// LabelPrompt.h - the label artwork prompt for one collection (docs/DESIGN.md, "Labels"). A label
// stands for the whole collection (it goes on the printed floppy that carries the collection's
// RFID tag), so the prompt never says "Disk n of N". Plain C++17, no ESP-IDF dependencies and no
// catalogue reader: main/ looks the catalogue values up and passes them in plain structs.
//
// The prompt is the user's brief (setting labels.brief, default main/label_prompt_default.txt)
// with its "[Describe the label here: …]" line replaced by the content section, which comes from
// the content template (setting labels.content, default DEFAULT_CONTENT) with its placeholders
// filled from the collection.
#pragma once
#include <string>
#include <vector>

namespace labelprompt {

constexpr const char *PLACEHOLDER = "[Describe the label here";  // the brief's placeholder line starts so
constexpr size_t SPINE_MAX = 32;   // characters of the title on the spine
constexpr size_t MAX_REFS = 4;     // reference images sent or linked

extern const char *const DEFAULT_CONTENT;  // the content template
extern const char *const DEFAULT_STYLE;    // labels.style's default

// How reference images are mentioned: attached to the request (on-drive generation), or linked
// below the sentence, one URL per line (copy-the-prompt).
enum class Refs { Attached, Linked };

// What the label says, after resolve().
struct Fields {
  std::string title;      // never empty
  std::string name;       // the collection's name: the back flap without publisher and year
  std::string publisher;  // "" unknown
  int year = 0;           // 0 unknown
  int of = 1;             // the collection's number of disks
  std::string style;      // the style notes ("" -> DEFAULT_STYLE)
  std::vector<std::string> refUrls;  // at most MAX_REFS
};

// What the collection, its disks and its catalogue title say.
struct Source {
  std::string name, title;  // the collection's
  struct Disk {
    std::string publisher;
    int year = 0;
  };
  std::vector<Disk> disks;  // the collection's disks, in order
  bool catalogue = false;   // a catalogue title is linked (below)
  std::string catName, catPublisher;
  int catYear = 0;
};
// The user's own fields always win; any left empty come from the catalogue title: the title (its
// name), the publisher and the year. Publisher and year are the disks' when they all agree. The
// title falls back to the collection's name. `of` is the number of disks.
Fields resolve(const Source &s);

// A catalogue image: kind 0 Logo, 1 Disc, 2 Fanart, 3 Screenshot; region code "EU", "UK", ...
struct RefImage {
  int kind = 0;
  std::string region;
  std::string url;
};
// At most one per kind, in the order Logo, Fanart, Disc, Screenshot; within a kind the first in
// region order EU, UK, WW, NA, then any.
std::vector<RefImage> pickReferences(const std::vector<RefImage> &all);

// The sentence about the reference images ("The attached reference images are …").
std::string referencesSentence(const std::string &title, Refs mode);

// The content section: the template's placeholders filled ({title}, {disks_part},
// {publisher_part}, {year_part}, {front_extra}, {spine}, {back}, {references_part}, {style}).
// A line made only of empty optional parts is left out; unknown {names} stay as they are.
std::string content(const std::string &tmpl, const Fields &f, Refs mode);

// The brief around its placeholder line: the prompt is before + content + after. Without the
// line, before is the brief and two newlines, after is "". reserve: the capacity given to
// `before` first (one allocation; the drive passes one large enough for PSRAM).
struct Split {
  std::string before, after;
  bool found = false;
};
Split splitBrief(const std::string &brief, size_t reserve = 0);
// The placeholder line's span [*start, *end) (without its newline). False if there's none.
bool findPlaceholder(const std::string &brief, size_t *start, size_t *end);
// The whole prompt, built in one allocation.
std::string build(const std::string &brief, const std::string &content);

// Removes the references sentence (and the linked URLs after it) from an edited content section:
// for a request that ends up with no reference images.
std::string withoutReferences(const std::string &content, const std::string &title);

// The first maxChars characters of UTF-8 text.
std::string cutUtf8(const std::string &s, size_t maxChars);

}  // namespace labelprompt
