// LabelPrompt.cpp - see LabelPrompt.h.
#include "LabelPrompt.h"

#include <string.h>

#include <map>

namespace labelprompt {

using std::string;

const char *const DEFAULT_CONTENT =
    "Title: {title}\n"
    "{disks_part}{publisher_part}{year_part}\n"
    "Base the artwork on the original Amiga release of {title}: use its original box art, logo and any characters,\n"
    "and the publisher's original artwork style and colours from the Amiga era. Do not invent a different logo.\n"
    "{references_part}\n"
    "TEXT TO PRINT (spell exactly):\n"
    "- Front panel: \"{title}\" as the logo or title{front_extra}.\n"
    "- Spine: \"{spine}\" (one short line, upside down as described above).\n"
    "- Back flap: \"{back}\" (upside down as described above).\n"
    "\n"
    "STYLE NOTES: {style}\n";

const char *const DEFAULT_STYLE = "Bright, bold colours that look good printed on a colour laser.";

namespace {

string trim(const string &s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
  return s.substr(a, b - a);
}

int regionRank(const string &r) {
  static const char *const ORDER[] = {"EU", "UK", "WW", "NA"};
  for (int i = 0; i < 4; i++)
    if (r == ORDER[i]) return i;
  return 4;
}

}  // namespace

string cutUtf8(const string &s, size_t maxChars) {
  size_t chars = 0;
  for (size_t i = 0; i < s.size(); i++) {
    if (((unsigned char)s[i] & 0xC0) == 0x80) continue;  // a continuation byte
    if (chars == maxChars) return s.substr(0, i);
    chars++;
  }
  return s;
}

Fields resolve(const Source &s) {
  Fields f;
  f.name = trim(s.name);
  f.title = trim(s.title);
  if (f.title.empty() && s.catalogue) f.title = trim(s.catName);
  if (f.title.empty()) f.title = f.name;
  f.of = s.disks.empty() ? 1 : (int)s.disks.size();
  // Publisher and year: what every disk says, when they agree.
  if (!s.disks.empty()) {
    string pub = trim(s.disks[0].publisher);
    int year = s.disks[0].year;
    for (const Source::Disk &d : s.disks) {
      if (trim(d.publisher) != pub) pub.clear();
      if (d.year != year) year = 0;
    }
    f.publisher = pub;
    f.year = year;
  }
  if (s.catalogue) {
    if (f.publisher.empty()) f.publisher = trim(s.catPublisher);
    if (!f.year) f.year = s.catYear;
  }
  return f;
}

std::vector<RefImage> pickReferences(const std::vector<RefImage> &all) {
  static const int KINDS[] = {0, 2, 1, 3};  // Logo, Fanart, Disc, Screenshot
  std::vector<RefImage> out;
  for (int kind : KINDS) {
    const RefImage *best = nullptr;
    for (const RefImage &r : all)
      if (r.kind == kind && !r.url.empty() && (!best || regionRank(r.region) < regionRank(best->region))) best = &r;
    if (best) out.push_back(*best);
    if (out.size() == MAX_REFS) break;
  }
  return out;
}

string referencesSentence(const string &title, Refs mode) {
  return string(mode == Refs::Attached ? "The attached reference images are" : "The reference images linked below are") +
         " the original Amiga artwork of " + title +
         " (logo, cover art, disk label, screenshot). Match their logo, characters, style and colours.";
}

string content(const string &tmpl, const Fields &f, Refs mode) {
  std::map<string, string> v;
  const string of = std::to_string(f.of);
  v["title"] = f.title;
  v["disks_part"] = f.of > 1 ? "The original came on " + of + " disks.\n" : "";
  v["publisher_part"] = f.publisher.empty() ? "" : "Publisher: " + f.publisher + "\n";
  v["year_part"] = f.year ? "Year: " + std::to_string(f.year) + "\n" : "";
  v["front_extra"] = f.of > 1 ? ", and \"" + of + " disks\" small in a bottom corner of the front panel" : "";
  v["spine"] = cutUtf8(f.title, SPINE_MAX);
  string back;
  if (!f.publisher.empty()) back = f.publisher;
  if (f.year) back += (back.empty() ? "" : " \xC2\xB7 ") + std::to_string(f.year);  // " · "
  v["back"] = back.empty() ? f.name : back;
  string refs;
  if (!f.refUrls.empty()) {
    refs = referencesSentence(f.title, mode);
    if (mode == Refs::Linked)
      for (const string &u : f.refUrls) refs += "\n" + u;
  }
  v["references_part"] = refs;
  v["style"] = f.style.empty() ? DEFAULT_STYLE : f.style;

  string out;
  out.reserve(tmpl.size() + 512 + refs.size());
  size_t pos = 0;
  while (pos <= tmpl.size()) {
    size_t eol = tmpl.find('\n', pos);
    const bool last = eol == string::npos;
    if (last) eol = tmpl.size();
    const string line = tmpl.substr(pos, eol - pos);
    string done;
    bool placeholders = false;
    for (size_t i = 0; i < line.size();) {
      if (line[i] == '{') {
        const size_t close = line.find('}', i + 1);
        if (close != string::npos) {
          const auto it = v.find(line.substr(i + 1, close - i - 1));
          if (it != v.end()) {
            done += it->second;
            placeholders = true;
            i = close + 1;
            continue;
          }
        }
      }
      done += line[i++];
    }
    if (placeholders) {
      while (!done.empty() && done.back() == '\n') done.pop_back();  // the parts' own line ends
      if (trim(done).empty()) {   // only empty optional parts: no line at all
        pos = eol + 1;
        if (last) break;
        continue;
      }
    }
    out += done;
    if (!last) out += '\n';
    if (last) break;
    pos = eol + 1;
  }
  return out;
}

bool findPlaceholder(const string &brief, size_t *start, size_t *end) {
  size_t pos = 0;
  while (pos < brief.size()) {
    size_t eol = brief.find('\n', pos);
    if (eol == string::npos) eol = brief.size();
    size_t a = pos;
    while (a < eol && (brief[a] == ' ' || brief[a] == '\t')) a++;
    if (brief.compare(a, strlen(PLACEHOLDER), PLACEHOLDER) == 0) {
      *start = pos;
      *end = eol;
      return true;
    }
    pos = eol + 1;
  }
  return false;
}

Split splitBrief(const string &brief, size_t reserve) {
  Split s;
  size_t a, b;
  s.before.reserve(reserve);
  if (findPlaceholder(brief, &a, &b)) {
    s.before.assign(brief, 0, a);
    s.after.assign(brief, b, string::npos);
    s.found = true;
    return s;
  }
  size_t n = brief.size();
  while (n && brief[n - 1] == '\n') n--;
  s.before.assign(brief, 0, n);
  s.before += "\n\n";
  return s;
}

string build(const string &brief, const string &content) {
  size_t n = content.size();
  while (n && content[n - 1] == '\n') n--;
  size_t a, b;
  const bool found = findPlaceholder(brief, &a, &b);
  string out;
  out.reserve(brief.size() + n + 3);  // one allocation for the whole prompt
  if (found) {
    out.append(brief, 0, a);
    out.append(content, 0, n);
    out.append(brief, b, string::npos);
  } else {
    size_t m = brief.size();
    while (m && brief[m - 1] == '\n') m--;
    out.append(brief, 0, m);
    out += "\n\n";
    out.append(content, 0, n);
  }
  if (out.empty() || out.back() != '\n') out += '\n';
  return out;
}

string withoutReferences(const string &content, const string &title) {
  string out = content;
  for (Refs m : {Refs::Attached, Refs::Linked}) {
    const string sentence = referencesSentence(title, m);
    const size_t at = out.find(sentence);
    if (at == string::npos) continue;
    size_t end = at + sentence.size();
    // The linked URLs, one per line, follow the sentence.
    while (end < out.size() && out[end] == '\n' && out.compare(end + 1, 4, "http") == 0) {
      const size_t eol = out.find('\n', end + 1);
      end = eol == string::npos ? out.size() : eol;
    }
    size_t start = at;
    if (end < out.size() && out[end] == '\n') end++;  // the whole line goes
    else if (start > 0 && out[start - 1] == '\n') start--;
    out.erase(start, end - start);
  }
  return out;
}

}  // namespace labelprompt
