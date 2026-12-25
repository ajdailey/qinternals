#include "name_table.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace qi::capture::detail {

void NameTable::Set(std::uint64_t address, Name name, std::int64_t time, std::uint32_t opener) {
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
    entry.opener = opener;
    slots_.Touch(*known);
  } else {
    const std::uint32_t at = slots_.Acquire();
    entries_.resize(std::max(entries_.size(), std::size_t{at} + 1));
    index_.Set(address, at);
    text_bytes_ += TextBytes(name);
    entries_.at(at) = {.address = address, .time = time, .name = std::move(name), .opener = opener};
  }
  while (index_.size() > limits_.entries || (text_bytes_ > limits_.bytes && index_.size() > 1)) {
    Remove(slots_.oldest());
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
  slots_.Touch(*known);
  const Entry& entry = entries_.at(*known);
  return {.name = entry.name, .time = entry.time, .opener = entry.opener};
}

std::size_t NameTable::RetainedBytes() const noexcept {
  return (entries_.capacity() * sizeof(Entry)) + slots_.RetainedBytes() + index_.RetainedBytes() +
         text_bytes_;
}

void NameTable::Remove(std::uint32_t at) {
  slots_.Release(at);
  Entry& entry = entries_.at(at);
  index_.Erase(entry.address);
  text_bytes_ -= TextBytes(entry.name);
  entry = Entry{};
}

}  // namespace qi::capture::detail
