// StoragePaths.cpp - see StoragePaths.h.
#include "StoragePaths.h"

#include <ctype.h>
#include <string.h>

namespace storepath {

namespace {
bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
constexpr size_t MAX_PATH = 200;
}  // namespace

Volume volumeOf(std::string_view path) {
  if (startsWith(path, "sd:/")) return Volume::Sd;
  if (startsWith(path, "builtin:") || startsWith(path, "embedded:")) return Volume::Program;
  if (!path.empty() && path[0] == '/') return Volume::Internal;
  return Volume::None;
}

const char *volumeName(Volume v) {
  switch (v) {
    case Volume::Internal: return "internal";
    case Volume::Sd: return "sd";
    case Volume::Program: return "program";
    default: return "";
  }
}

bool parseVolume(std::string_view s, Volume *v) {
  if (s == "internal") *v = Volume::Internal;
  else if (s == "sd") *v = Volume::Sd;
  else return false;
  return true;
}

bool isFile(std::string_view path) {
  const Volume v = volumeOf(path);
  return v == Volume::Internal || v == Volume::Sd;
}

std::string_view relPath(std::string_view path) {
  return volumeOf(path) == Volume::Sd ? path.substr(3) : path;
}

std::string vfsPath(std::string_view path, std::string_view internalMount, std::string_view sdMount) {
  switch (volumeOf(path)) {
    case Volume::Internal: return std::string(internalMount) + std::string(path);
    case Volume::Sd: return std::string(sdMount) + std::string(path.substr(3));
    default: return "";
  }
}

std::string onVolume(Volume v, std::string_view rel) {
  if (v == Volume::Sd) return "sd:" + std::string(rel);
  return std::string(rel);
}

std::string checkUserPath(std::string_view rel, bool allowRoot) {
  if (rel.empty() || rel[0] != '/') return "A path starts with /.";
  if (rel.size() > MAX_PATH) return "That path is too long (at most 200 characters).";
  for (unsigned char c : rel)
    if (c < 0x20 || c == 0x7F || c == '\\') return "That path has characters that can't be used.";
  if (rel == "/") return allowRoot ? "" : "Give a file, not the top folder.";
  if (rel.back() == '/') return "That path ends with /.";
  size_t i = 1;
  while (i <= rel.size()) {
    const size_t j = rel.find('/', i);
    const std::string_view seg = rel.substr(i, (j == std::string_view::npos ? rel.size() : j) - i);
    if (seg.empty() || seg == "." || seg == "..") return "That isn't a valid path.";
    if (j == std::string_view::npos) break;
    i = j + 1;
  }
  return "";
}

std::string join(std::string_view dir, std::string_view name) {
  std::string d(dir);
  if (d.empty() || d.back() != '/') d += '/';
  return d + std::string(name);
}

std::string_view fileName(std::string_view path) {
  const size_t s = path.find_last_of("/:");
  return s == std::string_view::npos ? path : path.substr(s + 1);
}

std::string_view dirName(std::string_view path) {
  const size_t s = path.rfind('/');
  if (s == std::string_view::npos) return "";
  if (s == 0 || (s == 3 && startsWith(path, "sd:/"))) return path.substr(0, s + 1);
  return path.substr(0, s);
}

namespace {
// The position of the extension's dot in the file name part, or path.size() if none.
size_t extAt(std::string_view path) {
  const size_t slash = path.find_last_of("/:");
  const size_t dot = path.rfind('.');
  if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash) ||
      dot == (slash == std::string_view::npos ? 0 : slash + 1))
    return path.size();
  return dot;
}
}  // namespace

std::string uniquePath(std::string_view path, const std::function<bool(const std::string &)> &taken) {
  std::string p(path);
  if (!taken(p)) return p;
  const size_t cut = extAt(path);
  for (int n = 2; n < 1000; n++) {
    p = std::string(path.substr(0, cut)) + " (" + std::to_string(n) + ")" + std::string(path.substr(cut));
    if (!taken(p)) return p;
  }
  return "";
}

std::string withSuffix(std::string_view path, std::string_view suffix) {
  const size_t cut = extAt(path);
  return std::string(path.substr(0, cut)) + std::string(suffix) + std::string(path.substr(cut));
}

namespace {
// Valid UTF-8 only, / \ : * ? " < > | , and control characters dropped, white space collapsed.
std::string cleanChars(std::string_view given) {
  std::string o;
  bool space = false;
  for (size_t i = 0; i < given.size();) {
    const unsigned char c = (unsigned char)given[i];
    size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    bool ok = len && i + len <= given.size() && !(len == 2 && c < 0xC2);
    for (size_t k = 1; ok && k < len; k++) ok = ((unsigned char)given[i + k] & 0xC0) == 0x80;
    if (!ok) {
      i++;
      continue;
    }
    if (len == 1) {
      if (c == ' ' || c == '\t') {
        space = !o.empty();
        i++;
        continue;
      }
      if (c < 0x20 || c == 0x7F || strchr("/\\:*?\"<>|,", (char)c)) {
        i++;
        continue;
      }
    }
    if (space) o += ' ';
    space = false;
    o.append(given.substr(i, len));
    i += len;
  }
  return o;
}

void trimEnds(std::string &o) {
  size_t a = 0;
  while (a < o.size() && (o[a] == ' ' || o[a] == '.')) a++;
  o.erase(0, a);
  while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
}

// Cut to at most n bytes, never inside a character.
void cutTo(std::string &o, size_t n) {
  if (o.size() <= n) return;
  size_t cut = n;
  while (cut > 0 && ((unsigned char)o[cut] & 0xC0) == 0x80) cut--;
  o.resize(cut);
  trimEnds(o);
}
}  // namespace

std::string safeImageName(std::string_view given) {
  std::string o = cleanChars(given);
  auto endsWithNoCase = [&](const char *ext) {
    const size_t n = strlen(ext);
    if (o.size() < n) return false;
    for (size_t k = 0; k < n; k++)
      if (tolower((unsigned char)o[o.size() - n + k]) != ext[k]) return false;
    return true;
  };
  for (const char *ext : {".adf.gz", ".adf", ".adz"})
    if (endsWithNoCase(ext)) {
      o.resize(o.size() - strlen(ext));
      break;
    }
  trimEnds(o);
  cutTo(o, 116);
  return o.empty() ? "" : o + ".adf";
}

std::string safeFolderName(std::string_view name) {
  std::string o = cleanChars(name);
  trimEnds(o);
  cutTo(o, 100);
  if (o.empty()) return o;
  // Windows' reserved device names, alone or before an extension.
  std::string stem = o.substr(0, o.find('.'));
  for (char &c : stem) c = (char)toupper((unsigned char)c);
  static const char *const R[] = {"CON", "PRN", "AUX", "NUL"};
  bool reserved = false;
  for (const char *r : R) reserved |= stem == r;
  if (stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) && stem[3] >= '1' && stem[3] <= '9')
    reserved = true;
  if (reserved) o += '_';
  return o;
}

void trackSpan(uint32_t &lo, uint32_t &hi, uint32_t trackBytes, uint32_t size) {
  if (hi <= lo || !trackBytes) return;
  lo -= lo % trackBytes;
  if (hi % trackBytes) hi += trackBytes - hi % trackBytes;
  if (hi > size) hi = size;
  if (lo > hi) lo = hi;
}

std::string pictureExt(std::string_view fileName) {
  const size_t dot = fileName.rfind('.');
  if (dot == std::string_view::npos) return "";
  std::string e(fileName.substr(dot));
  for (char &c : e)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  if (e == ".jpeg") return ".jpg";
  return e == ".jpg" || e == ".png" || e == ".webp" ? e : "";
}

std::string labelFile(std::string_view labelsDir, std::string_view folder, std::string_view ext) {
  std::string f(folder);
  f += "-label";
  f += ext.empty() ? std::string_view(".jpg") : ext;
  return join(join(labelsDir, folder), f);
}

std::string labelSibling(std::string_view labelPath, std::string_view kind) {
  const std::string_view dir = dirName(labelPath), file = fileName(labelPath);
  const size_t dot = file.rfind('.');
  std::string_view stem = dot == std::string_view::npos ? file : file.substr(0, dot);
  const bool named = stem.size() > 6 && stem.substr(stem.size() - 6) == "-label";
  std::string name;
  if (kind == "thumb") {
    name = std::string(named ? stem.substr(0, stem.size() - 6) : stem) + "-thumb.jpg";
  } else {
    name = std::string(stem) + ".new.jpg";
  }
  return join(dir, name);
}

bool labelCandidateName(std::string_view n) {
  if (pictureExt(n).empty() || n.substr(0, 2) == "._") return false;
  std::string l(n);
  for (char &c : l)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return l.find("-thumb.") == std::string::npos && l.find(".new.") == std::string::npos &&
         l.find(".part") == std::string::npos;
}

const char *cardType(bool highCapacity, uint64_t bytes) {
  if (!highCapacity) return "SDSC";
  return bytes > 32ull * 1024 * 1024 * 1024 ? "SDXC" : "SDHC";
}

}  // namespace storepath
