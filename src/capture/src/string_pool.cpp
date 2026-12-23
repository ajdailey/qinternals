#include "qi/capture/string_pool.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/capture/hash_index.h"

namespace qi::capture {

StringId StringPool::Add(std::wstring_view text) {
  text = text.substr(0, kMaxChars);
  if (text.empty()) {
    return 0;
  }
  if (used_ + 1 + text.size() > kBlockChars) {
    if (blocks_.size() == kMaxBlocks) {
      return 0;
    }
    blocks_.push_back(std::make_unique<std::vector<wchar_t>>(kBlockChars));
    // Position 0 of the first block is the empty string's.
    used_ = blocks_.size() == 1 ? 1 : 0;
    published_.at(blocks_.size() - 1).store(blocks_.back().get(), std::memory_order_release);
  }
  const std::size_t block = blocks_.size() - 1;
  const std::size_t at = used_;
  blocks_.back()->at(at) = static_cast<wchar_t>(text.size());
  std::ranges::copy(text, std::span(*blocks_.back()).subspan(at + 1).begin());
  used_ = at + 1 + text.size();
  return static_cast<StringId>((block * kBlockChars) + at);
}

std::wstring_view StringPool::Text(StringId id) const {
  const std::size_t block = id / kBlockChars;
  if (id == 0 || block >= kMaxBlocks) {
    return {};
  }
  const std::vector<wchar_t>* chars = published_.at(block).load(std::memory_order_acquire);
  if (chars == nullptr) {
    return {};
  }
  const std::size_t at = id % kBlockChars;
  const auto length = static_cast<std::size_t>(chars->at(at));
  return std::wstring_view(chars->data(), chars->size()).substr(at + 1, length);
}

StringId StringInterner::Intern(std::wstring_view text) {
  text = text.substr(0, StringPool::kMaxChars);
  if (text.empty()) {
    return 0;
  }
  if ((size_ + 1) * 4 > slots_.size() * 3) {
    Grow();
  }
  const auto hash = static_cast<std::uint32_t>(MixBits(std::hash<std::wstring_view>{}(text)));
  const std::size_t mask = slots_.size() - 1;
  for (std::size_t at = hash & mask;; at = (at + 1) & mask) {
    Slot& slot = slots_.at(at);
    if (slot.id == 0) {
      const StringId id = pool_->Add(text);
      if (id != 0) {
        slot = Slot{.hash = hash, .id = id};
        ++size_;
      }
      return id;
    }
    if (slot.hash == hash && pool_->Text(slot.id) == text) {
      return slot.id;
    }
  }
}

void StringInterner::Grow() {
  std::vector<Slot> old =
      std::exchange(slots_, std::vector<Slot>(slots_.empty() ? kFirstSlots : slots_.size() * 2));
  const std::size_t mask = slots_.size() - 1;
  for (const Slot& slot : old) {
    if (slot.id == 0) {
      continue;
    }
    std::size_t at = slot.hash & mask;
    while (slots_.at(at).id != 0) {
      at = (at + 1) & mask;
    }
    slots_.at(at) = slot;
  }
}

}  // namespace qi::capture
