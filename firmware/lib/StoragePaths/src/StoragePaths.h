// StoragePaths.h - the drive's two storage volumes and their path scheme, plus small pieces of
// SD card logic that need no hardware. Plain C++17, no ESP-IDF dependencies (unit-tested on the
// PC). docs/DESIGN.md, "SD card".
//
// Paths:
//   /<path>       the drive's own storage (LittleFS, mounted at /littlefs)  -> Volume::Internal
//   sd:/<path>    the SD card (FAT, mounted at /sd)                          -> Volume::Sd
//   builtin:<n>, embedded:<n>   images in the firmware                       -> Volume::Program
#pragma once
#include <stdint.h>

#include <functional>
#include <string>
#include <string_view>

namespace storepath {

enum class Volume { None, Internal, Sd, Program };

Volume volumeOf(std::string_view path);
const char *volumeName(Volume v);                     // "internal", "sd", "program", ""
bool parseVolume(std::string_view s, Volume *v);      // "internal" or "sd" only
bool isFile(std::string_view path);                   // on a volume with files (internal or sd)

// The file's path in the VFS: "/images/x.adf" -> "<internalMount>/images/x.adf",
// "sd:/a/b.adf" -> "<sdMount>/a/b.adf". "" for program images and anything else.
std::string vfsPath(std::string_view path, std::string_view internalMount, std::string_view sdMount);
// The path within its volume: "sd:/a/b" -> "/a/b", "/a" -> "/a".
std::string_view relPath(std::string_view path);
// A volume's path for `rel` (which starts with '/'): (Sd, "/a") -> "sd:/a"; (Internal, "/a") -> "/a".
std::string onVolume(Volume v, std::string_view rel);

// A path given by a user to the storage API (within a volume): starts with '/', no "." or ".."
// segments, no empty segments, no control characters, at most 200 characters, no trailing '/'
// (except "/" itself when allowRoot). "" if fine, else a plain-language reason.
std::string checkUserPath(std::string_view rel, bool allowRoot);

std::string join(std::string_view dir, std::string_view name);  // "/a" + "b" -> "/a/b"; "/" + "b" -> "/b"
std::string_view fileName(std::string_view path);                 // after the last '/' (or ':')
std::string_view dirName(std::string_view path);                  // before the last '/' ("/" for "/x")

// "<dir>/x.adf" -> "<dir>/x (2).adf", "(3)", ...: the path itself if taken() is false for it,
// else the first numbered variant that isn't taken ("" after 999 tries).
std::string uniquePath(std::string_view path, const std::function<bool(const std::string &)> &taken);
// Inserts `suffix` before the extension: ("/images/x.adf", "-recovered") -> "/images/x-recovered.adf".
std::string withSuffix(std::string_view path, std::string_view suffix);

// A disk image's file name from the name a user gave (an uploaded file's): drops / \ : * ? " < >
// | , and control characters (FAT can't hold the first nine; library paths can't hold commas) and
// invalid UTF-8, collapses spaces, trims spaces and dots at the ends, takes off a .adf / .adz /
// .adf.gz extension, cuts the result (at a character boundary) so that with ".adf" it is at most
// 120 bytes, and adds ".adf". "" when nothing usable is left.
std::string safeImageName(std::string_view given);

// A folder name for a collection (images/<folder>/<disk files>): the same characters dropped as
// safeImageName, spaces collapsed, the ends trimmed of spaces and dots, at most 100 bytes (cut at
// a character boundary); a name Windows reserves (CON, PRN, AUX, NUL, COM1-9, LPT1-9, any case,
// with or without an extension) gets a '_' added. "" when nothing usable is left.
std::string safeFolderName(std::string_view name);

// ---- Label pictures: <labels dir>/<folder>/<folder>-label.<ext>, beside <folder>-thumb.jpg and,
// while a generated one waits to be accepted, <folder>-label.new.jpg.
// A picture file's extension, lower case with the dot (".jpg", ".png", ".webp"; ".jpeg" -> ".jpg"),
// or "" for anything else.
std::string pictureExt(std::string_view fileName);
// "<labelsDir>/<folder>/<folder>-label<ext>" (ext "" -> ".jpg").
std::string labelFile(std::string_view labelsDir, std::string_view folder, std::string_view ext);
// The thumbnail ("thumb": "<dir>/x-thumb.jpg") or the generated candidate ("new":
// "<dir>/x-label.new.jpg") beside a label "<dir>/x-label.<ext>". A label named otherwise gets
// "<dir>/<its stem>-thumb.jpg" / "<dir>/<its stem>.new.jpg".
std::string labelSibling(std::string_view labelPath, std::string_view kind);
// A file a scan may take as a label: a picture, not a thumbnail, candidate, part file or a Mac's
// "._" shadow.
bool labelCandidateName(std::string_view fileName);

// Rounds the byte span [lo, hi) out to whole tracks of trackBytes, within an image of `size`
// bytes. An empty span stays empty.
void trackSpan(uint32_t &lo, uint32_t &hi, uint32_t trackBytes, uint32_t size);

// "SDSC", "SDHC" or "SDXC": the capacity class from the card's OCR (high capacity) and size.
const char *cardType(bool highCapacity, uint64_t bytes);

// Decides from status polls (the card answering CMD13) when a card has been pulled out: two
// failures in a row. A success resets the count.
class Presence {
public:
  explicit Presence(int limit = 2) : limit_(limit) {}
  // Returns true once, on the poll that decides the card is gone.
  bool poll(bool ok) {
    if (ok) {
      fails_ = 0;
      return false;
    }
    return ++fails_ == limit_;
  }
  void reset() { fails_ = 0; }
  int failures() const { return fails_; }

private:
  int limit_;
  int fails_ = 0;
};

}  // namespace storepath
