// RfidTracker.cpp - see RfidTracker.h.
#include "RfidTracker.h"

namespace rfidtrack {

void Tracker::update(uint32_t now, const std::string &uid, std::vector<Event> &out) {
  if (!candidate_.empty() && now - candSeen_ > removeMs_) {  // the candidate went away
    candidate_.clear();
    reads_ = 0;
  }
  if (!uid.empty() && uid == present_) {
    lastSeen_ = now;
    candidate_.clear();  // a stray read of another tag doesn't count towards replacing this one
    reads_ = 0;
  } else if (!uid.empty()) {
    if (uid != candidate_) {
      candidate_ = uid;
      reads_ = 0;
    }
    reads_++;
    candSeen_ = now;
    if (reads_ >= confirm_) {
      if (!present_.empty()) out.push_back({Event::Left, present_});
      present_ = uid;
      lastSeen_ = since_ = now;
      out.push_back({Event::Arrived, present_});
      candidate_.clear();
      reads_ = 0;
    }
  }
  if (!present_.empty() && now - lastSeen_ >= removeMs_) {
    out.push_back({Event::Left, present_});
    present_.clear();
  }
}

void Tracker::unsure(uint32_t now) {
  if (!present_.empty()) lastSeen_ = now;
}

void Tracker::forget() {
  present_.clear();
  candidate_.clear();
  reads_ = 0;
}

}  // namespace rfidtrack
