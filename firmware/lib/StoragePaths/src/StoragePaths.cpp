// StoragePaths.cpp - see StoragePaths.h.
#include "StoragePaths.h"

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

void trackSpan(uint32_t &lo, uint32_t &hi, uint32_t trackBytes, uint32_t size) {
  if (hi <= lo || !trackBytes) return;
  lo -= lo % trackBytes;
  if (hi % trackBytes) hi += trackBytes - hi % trackBytes;
  if (hi > size) hi = size;
  if (lo > hi) lo = hi;
}

const char *cardType(bool highCapacity, uint64_t bytes) {
  if (!highCapacity) return "SDSC";
  return bytes > 32ull * 1024 * 1024 * 1024 ? "SDXC" : "SDHC";
}

}  // namespace storepath
