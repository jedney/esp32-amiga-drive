// RfidTracker.h - turns the reader's polls into tag events: a tag has Arrived once it was read
// twice, and Left once it hasn't been read for removeMs (polls miss a tag now and then, so one
// empty poll isn't a removal). A different tag replacing it gives Left, then Arrived. Plain
// C++17, no ESP-IDF dependencies. UIDs are opaque strings (hex).
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

namespace rfidtrack {

struct Event {
  enum Type : uint8_t { Arrived, Left } type;
  std::string uid;
};

class Tracker {
public:
  explicit Tracker(uint32_t removeMs = 1500, int confirmReads = 2) : removeMs_(removeMs), confirm_(confirmReads) {}
  void setRemoveMs(uint32_t ms) { removeMs_ = ms; }
  uint32_t removeMs() const { return removeMs_; }

  // One poll at `now` (ms): uid = the tag read, or "" for none. Appends what happened to `out`.
  // A tag arrives after `confirmReads` reads with no other tag in between and no gap longer
  // than removeMs.
  void update(uint32_t now, const std::string &uid, std::vector<Event> &out);
  // A poll that can't say (more than one tag answered, a garbled answer): the present tag is
  // still taken to be there, and nothing new arrives.
  void unsure(uint32_t now);
  // Forgets the present tag without a Left event (the reader stopped answering, or was turned
  // off: that isn't the tag being taken away).
  void forget();

  const std::string &present() const { return present_; }  // "" for none
  uint32_t presentSince() const { return since_; }

private:
  uint32_t removeMs_;
  int confirm_;
  std::string present_;    // the tag that arrived
  uint32_t lastSeen_ = 0;  // when it was last read
  uint32_t since_ = 0;     // when it arrived
  std::string candidate_;  // a tag on its way to arriving
  int reads_ = 0;
  uint32_t candSeen_ = 0;
};

}  // namespace rfidtrack
