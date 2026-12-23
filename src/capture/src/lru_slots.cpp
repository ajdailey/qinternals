#include "lru_slots.h"

#include <cstdint>

namespace qi::capture::detail {

std::uint32_t LruSlots::Acquire() {
  if (free_ == kNone) {
    links_.emplace_back();
    free_ = static_cast<std::uint32_t>(links_.size() - 1);
  }
  const std::uint32_t slot = free_;
  free_ = links_.at(slot).next;
  LinkFirst(slot);
  return slot;
}

void LruSlots::Touch(std::uint32_t slot) {
  if (first_ != slot) {
    Unlink(slot);
    LinkFirst(slot);
  }
}

void LruSlots::Release(std::uint32_t slot) {
  Unlink(slot);
  links_.at(slot).next = free_;
  free_ = slot;
}

void LruSlots::Unlink(std::uint32_t slot) {
  const Link link = links_.at(slot);
  (link.previous != kNone ? links_.at(link.previous).next : first_) = link.next;
  (link.next != kNone ? links_.at(link.next).previous : last_) = link.previous;
}

void LruSlots::LinkFirst(std::uint32_t slot) {
  links_.at(slot) = {.previous = kNone, .next = first_};
  (first_ != kNone ? links_.at(first_).previous : last_) = slot;
  first_ = slot;
}

}  // namespace qi::capture::detail
