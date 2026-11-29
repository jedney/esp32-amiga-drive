// label_store.h - the collections' label pictures as files (docs/DESIGN.md, "Labels"). One label
// per collection, in a folder per collection like its images:
//   <labels dir>/<folder>/<folder>-label.jpg      the label (a PNG or WebP copied in on a PC stays one)
//   <labels dir>/<folder>/<folder>-thumb.jpg      its thumbnail, made by the web page
//   <labels dir>/<folder>/<folder>-label.new.jpg  a generated candidate, until accepted or discarded
// <labels dir> is /labels in the drive's memory or sd:<sd.root>/labels on the card; a new label
// goes where storage.labels says, a replaced one stays on its volume. The library's
// Collection.label holds the label's path (libstore::setLabel).
//
// Every change takes the labels lock for its whole length (so a picture is never moved while it
// is written); the storage task's spare-time work only tries it. Lock order: labels, then the
// library. Call the writes from a task that may do file I/O (a web worker, the label job, the
// jobs task).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "Library.h"
#include "StoragePaths.h"

namespace labels {

constexpr size_t MAX_BYTES = 6 * 1024 * 1024;   // a label picture
constexpr size_t MAX_THUMB = 512 * 1024;        // a thumbnail

// A collection's label, from the library alone (no file I/O; any task).
struct Info {
  bool found = false;      // the collection exists
  std::string name;        // the collection's name
  std::string label;       // its label's path, "" for none
  std::string thumb;       // where its thumbnail is (or would be)
  std::string candidate;   // a generated candidate waiting, "" for none
  std::string etag;        // changes whenever the label or thumbnail does
};
Info info(const std::string &collId);
// The ETag of a collection's label (call inside libstore::read(): no library lock taken). "" for none.
std::string etagOf(const library::Collection &c);
// "image/jpeg", "image/png", "image/webp" from a path's extension.
const char *mimeOf(const std::string &path);
// The picture's type from its first bytes: ".jpg", ".png", ".webp", or "" if it is none of them.
std::string sniff(const uint8_t *p, size_t n);

// Reads the next piece of a body into buf (at most len); returns the bytes read, 0 at the end, -1
// on an error (the client stopped sending).
using Reader = std::function<int(uint8_t *buf, size_t len)>;

// Replaces the label with n bytes from `read` (the first `head` bytes already read into `first`),
// written as <folder>-label<ext> in one pass (.part, fsync, rename). The old thumbnail is deleted:
// the page makes a new one. thumb: the thumbnail instead (the label must exist).
library::Result save(const std::string &collId, bool thumb, const std::string &ext, const uint8_t *first, size_t head,
                     size_t n, const Reader &read);
// A generated picture (JPEG in RAM) as the collection's candidate. *path: where it is.
library::Result saveCandidate(const std::string &collId, const uint8_t *data, size_t n, std::string *path);
library::Result accept(const std::string &collId);   // the candidate becomes the label
library::Result discard(const std::string &collId);  // the candidate is deleted
library::Result remove(const std::string &collId);   // the label, thumbnail and candidate are deleted

// Deletes a label's files (label, thumbnail, candidate) and its folder if empty. For a collection
// that is being deleted (called with the library locked: takes no labels lock).
void deleteFiles(const std::string &labelPath);

// Moving labels to the other volume (storage jobs). checkMove(): the checks that need no file I/O.
library::Result checkMove(const std::string &collId, storepath::Volume to, std::string *name = nullptr,
                          std::string *fromVolume = nullptr);
library::Result move(const std::string &collId, storepath::Volume to, std::string *newPath);

// The storage task's spare time (libstore): imports pictures copied into labels/<folder>/ on a PC
// after requestScan(), else moves one label to where its collection's folder now is. False when
// there was nothing to do (or the labels lock is busy).
bool idleStep();
void requestScan();
// Folders in a labels dir that hold pictures but belong to no collection (the last scan).
std::vector<std::string> unmatched();

}  // namespace labels
