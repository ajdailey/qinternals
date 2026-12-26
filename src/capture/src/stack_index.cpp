#include "qi/capture/stack_index.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "qi/capture/hash_index.h"

namespace qi::capture {

std::uint32_t StackIndex::HashOf(const Key& key) const noexcept {
  std::uint64_t hash = MixBits(key.modules ^ seed_);
  for (const std::uint64_t address : key.addresses) {
    hash = MixBits(hash ^ address);
  }
  return static_cast<std::uint32_t>(hash);
}

std::size_t StackIndex::ProbesOf(const Key& key) const {
  if (slots_.empty()) {
    return 0;
  }
  const std::uint32_t hash = HashOf(key);
  const std::size_t mask = slots_.size() - 1;
  std::size_t probes = 1;
  for (std::size_t at = hash & mask; slots_.at(at).at != 0; at = (at + 1) & mask) {
    const std::span<const std::uint64_t> entry = At(slots_.at(at));
    if (slots_.at(at).hash == hash && entry.front() == key.modules &&
        std::ranges::equal(entry.subspan(kHeaderWords, entry.subspan(1).front()), key.addresses)) {
      break;
    }
    ++probes;
  }
  return probes;
}

std::span<const std::uint64_t> StackIndex::At(const Slot& slot) const {
  const std::size_t word = slot.at - 1;
  return std::span<const std::uint64_t>(*blocks_.at(word / kBlockWords))
      .subspan(word % kBlockWords);
}

bool StackIndex::Find(const Key& key, std::vector<std::uint32_t>& frames) const {
  if (slots_.empty()) {
    return false;
  }
  const std::uint32_t hash = HashOf(key);
  const std::size_t count = key.addresses.size();
  const std::size_t mask = slots_.size() - 1;
  for (std::size_t at = hash & mask; slots_.at(at).at != 0; at = (at + 1) & mask) {
    if (slots_.at(at).hash != hash) {
      continue;
    }
    const std::span<const std::uint64_t> entry = At(slots_.at(at));
    if (entry.front() != key.modules || entry.subspan(1).front() != count ||
        !std::ranges::equal(entry.subspan(kHeaderWords, count), key.addresses)) {
      continue;
    }
    const std::size_t before = frames.size();
    frames.resize(before + count);
    const std::span<std::uint32_t> added = std::span(frames).subspan(before);
    std::memcpy(added.data(), entry.subspan(kHeaderWords + count).data(), added.size_bytes());
    return true;
  }
  return false;
}

void StackIndex::Add(const Key& key, std::span<const std::uint32_t> frames) {
  const std::size_t count = key.addresses.size();
  const std::size_t words = kHeaderWords + count + ((count + 1) / 2);
  const std::size_t slots = SlotsForNext();
  const bool block = used_ + words > kBlockWords;
  if (BytesOf(slots, blocks_.size() + (block ? 1 : 0)) > most_bytes_) {
    return;
  }
  if (slots != slots_.size()) {
    Resize(slots);
  }
  if (block) {
    blocks_.push_back(std::make_unique<std::vector<std::uint64_t>>(kBlockWords));
    used_ = 0;
  }
  const std::span<std::uint64_t> entry = std::span(*blocks_.back()).subspan(used_, words);
  entry.front() = key.modules;
  entry.subspan(1).front() = count;
  std::ranges::copy(key.addresses, entry.subspan(kHeaderWords).begin());
  std::memcpy(entry.subspan(kHeaderWords + count).data(), frames.data(), frames.size_bytes());
  const std::uint32_t hash = HashOf(key);
  EmptySlot(hash) = {
      .hash = hash,
      .at = static_cast<std::uint32_t>(((blocks_.size() - 1) * kBlockWords) + used_ + 1)};
  used_ += words;
  ++size_;
}

StackIndex::Slot& StackIndex::EmptySlot(std::uint32_t hash) {
  const std::size_t mask = slots_.size() - 1;
  std::size_t at = hash & mask;
  while (slots_.at(at).at != 0) {
    at = (at + 1) & mask;
  }
  return slots_.at(at);
}

std::size_t StackIndex::SlotsForNext() const noexcept {
  if ((size_ + 1) * 4 <= slots_.size() * 3) {
    return slots_.size();
  }
  return slots_.empty() ? kFirstSlots : 2 * slots_.size();
}

void StackIndex::Resize(std::size_t slots) {
  const std::vector<Slot> old = std::exchange(slots_, std::vector<Slot>(slots));
  for (const Slot& slot : old) {
    if (slot.at != 0) {
      EmptySlot(slot.hash) = slot;
    }
  }
}

}  // namespace qi::capture
