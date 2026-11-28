// DiskName.cpp - see DiskName.h. Keep in step with web/core/diskname.js.
#include "DiskName.h"

#include <ctype.h>

namespace library {

namespace {

using std::string;
using std::string_view;

bool isSep(char c) { return c == ' ' || c == '_' || c == '-' || c == '.'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

string lower(string_view s) {
  string o(s);
  for (char &c : o) c = (char)tolower((unsigned char)c);
  return o;
}

string trimSpaces(string_view s) {
  size_t a = 0, b = s.size();
  while (a < b && isspace((unsigned char)s[a])) a++;
  while (b > a && isspace((unsigned char)s[b - 1])) b--;
  return string(s.substr(a, b - a));
}

// '_' -> ' ', runs of white space -> one space, trimmed; trailing " -" and the like dropped.
string tidy(string_view s) {
  string o;
  bool space = false;
  for (char c : s) {
    if (c == '_' || isspace((unsigned char)c)) {
      space = !o.empty();
      continue;
    }
    if (space) o += ' ';
    space = false;
    o += c;
  }
  while (!o.empty() && (o.back() == ' ' || o.back() == '-' || o.back() == '_')) o.pop_back();
  return o;
}

// Reads digits at s[*i] (at most 3). False if there are none.
bool number(string_view s, size_t *i, int *v) {
  size_t k = *i;
  int n = 0, digits = 0;
  while (k < s.size() && isDigit(s[k]) && digits < 3) n = n * 10 + (s[k++] - '0'), digits++;
  if (!digits || (k < s.size() && isDigit(s[k]))) return false;
  *i = k;
  *v = n;
  return true;
}

void skipSpaces(string_view s, size_t *i) {
  while (*i < s.size() && s[*i] == ' ') (*i)++;
}

// "1990", "1990-05-12", "19xx", "199x": a TOSEC date. *year 0 when not all digits.
bool yearGroup(string_view g, int *year) {
  if (g.size() < 4 || (g.substr(0, 2) != "19" && g.substr(0, 2) != "20")) return false;
  if (g.size() > 4 && g[4] != '-') return false;
  bool digits = true;
  for (size_t k = 2; k < 4; k++) {
    if (isDigit(g[k])) continue;
    if (g[k] != 'x' && g[k] != 'X') return false;
    digits = false;
  }
  *year = digits ? (g[0] - '0') * 1000 + (g[1] - '0') * 100 + (g[2] - '0') * 10 + (g[3] - '0') : 0;
  if (*year && (*year < 1970 || *year > 2100)) *year = 0;
  return true;
}

// "disk 1 of 3 ...", "disk2", "1 of 3" (already lower case).
bool diskGroup(string_view g, int *n, int *of) {
  size_t i = 0;
  const bool word = g.substr(0, 4) == "disk";
  if (word) i = 4;
  skipSpaces(g, &i);
  int a = 0, b = 0;
  if (!number(g, &i, &a)) return false;
  skipSpaces(g, &i);
  if (g.substr(i, 2) == "of") {
    i += 2;
    skipSpaces(g, &i);
    if (!number(g, &i, &b)) return false;
  } else if (!word) {
    return false;  // "(1990)" and the like are not disk numbers
  }
  if (!word && i != g.size()) return false;
  *n = a;
  *of = b;
  return true;
}

// "1/3".
bool slashGroup(string_view g, int *n, int *of) {
  size_t i = 0;
  int a = 0, b = 0;
  if (!number(g, &i, &a) || i >= g.size() || g[i] != '/') return false;
  i++;
  if (!number(g, &i, &b) || i != g.size()) return false;
  *n = a;
  *of = b;
  return true;
}

// A "disk N [of M]" suffix of t. *cut: where the title ends.
bool diskSuffix(const string &t, size_t *cut, int *n, int *of) {
  const string l = lower(t);
  for (size_t at = l.rfind("disk"); at != string::npos; at = at ? l.rfind("disk", at - 1) : string::npos) {
    size_t i = at + 4;
    while (i < l.size() && isSep(l[i]) && l[i] != '.') i++;
    int a = 0, b = 0;
    if (!number(l, &i, &a)) continue;
    size_t j = i;
    while (j < l.size() && (l[j] == ' ' || l[j] == '_')) j++;
    if (l.substr(j, 2) == "of") {
      j += 2;
      while (j < l.size() && (l[j] == ' ' || l[j] == '_')) j++;
      if (number(l, &j, &b)) i = j;
    }
    if (i != l.size()) continue;
    *cut = at;
    *n = a;
    *of = b;
    return true;
  }
  return false;
}

// "_d1", " d2", "-d3": a 'd' after a separator, then 1-2 digits, at the end.
bool dSuffix(const string &t, size_t *cut, int *n) {
  size_t k = t.size();
  while (k > 0 && isDigit(t[k - 1])) k--;
  const size_t digits = t.size() - k;
  if (digits < 1 || digits > 2 || k < 3) return false;
  if (t[k - 1] != 'd' && t[k - 1] != 'D') return false;
  const char sep = t[k - 2];
  if (sep != '_' && sep != ' ' && sep != '-') return false;
  *cut = k - 2;
  *n = 0;
  for (size_t i = k; i < t.size(); i++) *n = *n * 10 + (t[i] - '0');
  return true;
}

// "-1", "_2", " - 3": one digit after '-' or '_' (not "F-16", not "Lemmings 2").
bool digitSuffix(const string &t, size_t *cut, int *n) {
  if (t.size() < 3 || !isDigit(t.back()) || isDigit(t[t.size() - 2])) return false;
  size_t k = t.size() - 1;
  while (k > 0 && t[k - 1] == ' ') k--;
  if (k == 0 || (t[k - 1] != '-' && t[k - 1] != '_')) return false;
  k--;
  while (k > 0 && t[k - 1] == ' ') k--;
  if (k == 0) return false;
  *cut = k;
  *n = t.back() - '0';
  return true;
}

}  // namespace

NameParts parseDiskName(string_view stem) {
  NameParts p;
  const string s = trimSpaces(stem);
  const size_t first = s.find_first_of("([");
  string title = s.substr(0, first == string::npos ? s.size() : first);
  string stripped = title;  // the name with every group taken out (when the title is empty)
  int n = 0, of = 0;
  bool prevYear = false, havePub = false;
  for (size_t i = first; i != string::npos && i < s.size();) {
    const char close = s[i] == '(' ? ')' : ']';
    const size_t j = s.find(close, i + 1);
    if (j == string::npos) {
      stripped += s.substr(i);
      break;
    }
    const string g = trimSpaces(string_view(s).substr(i + 1, j - i - 1));
    const string lg = lower(g);
    bool year = false;
    int y = 0, a = 0, b = 0;
    if (s[i] == '(') {
      if (!p.year && !prevYear && yearGroup(lg, &y)) {
        p.year = y;
        year = true;
      } else if (!n && diskGroup(lg, &a, &b)) {
        n = a;
        of = b;
      } else if (prevYear && !havePub) {
        havePub = true;
        if (g != "-") p.publisher = g;
      }
    } else if (!n && slashGroup(lg, &a, &b)) {
      n = a;
      of = b;
    }
    prevYear = year;
    const size_t next = s.find_first_of("([", j + 1);
    stripped += s.substr(j + 1, (next == string::npos ? s.size() : next) - j - 1);
    i = next;
  }
  title = trimSpaces(title);
  if (title.empty()) title = trimSpaces(stripped);
  if (!n) {
    size_t cut = 0;
    if (diskSuffix(title, &cut, &n, &of) || dSuffix(title, &cut, &n) || digitSuffix(title, &cut, &n)) {
      const string rest = tidy(title.substr(0, cut));
      if (!rest.empty()) title = title.substr(0, cut);
      else n = of = 0;
    }
  }
  if (n < 1 || n > 24) n = of = 0;
  if (of && (of < n || of > 24)) of = 0;
  p.n = n;
  p.of = of;
  p.base = tidy(title);
  if (p.base.empty()) p.base = tidy(s);
  return p;
}

}  // namespace library
