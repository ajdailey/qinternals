#include "name_table.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace qi::capture::detail {

void NameTable::Set(std::uint64_t address, Name name, std::int64_t time) {
  if (address == 0 || !name || name->empty()) {
    return;
  }
  if (const std::optional<std::uint32_t> known = index_.Find(address)) {
    Entry& entry = entries_.at(*known);
    if (entry.time > time) {
      return;
    }
    text_bytes_ = text_bytes_ - TextBytes(entry.name) + TextBytes(name);
    entry.name = std::move(name);
    entry.time = time;
    Unlink(*known);
    LinkFirst(*known);
  } else {
    if (free_ == kNone) {
      entries_.emplace_back();
      free_ = static_cast<std::uint32_t>(entries_.size() - 1);
    }
    const std::uint32_t at = free_;
    index_.Set(address, at);
    Entry& entry = entries_.at(at);
    free_ = entry.next;
    text_bytes_ += TextBytes(name);
    entry = Entry{.address = address, .time = time, .name = std::move(name)};
    LinkFirst(at);
  }
  while (index_.size() > limits_.entries || (text_bytes_ > limits_.bytes && index_.size() > 1)) {
    Remove(last_);
    ++evicted_;
  }
}

void NameTable::Erase(std::uint64_t address, std::int64_t time) {
  if (const std::optional<std::uint32_t> known = NotAfter(index_.Find(address), time)) {
    Remove(*known);
  }
}

std::optional<std::uint32_t> NameTable::NotAfter(std::optional<std::uint32_t> at,
                                                 std::int64_t time) const {
  return at && entries_.at(*at).time <= time ? at : std::nullopt;
}

NameTable::Found NameTable::Find(std::uint64_t address) {
  const std::optional<std::uint32_t> known = address != 0 ? index_.Find(address) : std::nullopt;
  if (!known) {
    return {};
  }
  if (first_ != *known) {
    Unlink(*known);
    LinkFirst(*known);
  }
  const Entry& entry = entries_.at(*known);
  return {.name = entry.name, .time = entry.time};
}

std::size_t NameTable::RetainedBytes() const noexcept {
  return (entries_.capacity() * sizeof(Entry)) + index_.RetainedBytes() + text_bytes_;
}

void NameTable::Unlink(std::uint32_t at) {
  Entry& entry = entries_.at(at);
  (entry.previous != kNone ? entries_.at(entry.previous).next : first_) = entry.next;
  (entry.next != kNone ? entries_.at(entry.next).previous : last_) = entry.previous;
  entry.previous = kNone;
  entry.next = kNone;
}

void NameTable::LinkFirst(std::uint32_t at) {
  Entry& entry = entries_.at(at);
  entry.next = first_;
  (first_ != kNone ? entries_.at(first_).previous : last_) = at;
  first_ = at;
}

void NameTable::Remove(std::uint32_t at) {
  Unlink(at);
  Entry& entry = entries_.at(at);
  index_.Erase(entry.address);
  text_bytes_ -= TextBytes(entry.name);
  entry = Entry{};
  entry.next = free_;
  free_ = at;
}

}  // namespace qi::capture::detail
