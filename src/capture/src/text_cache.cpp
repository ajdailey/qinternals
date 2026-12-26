#include "text_cache.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace qi::capture::detail {

std::optional<std::string_view> TextCache::Find(std::uint32_t number) const {
  if (number >= refs_.size() || refs_.at(number).at == 0) {
    return std::nullopt;
  }
  const Ref& ref = refs_.at(number);
  if (ref.size == 0) {
    return std::string_view();  // Its place can be past the last block.
  }
  const std::size_t at = ref.at - 1;
  return std::string_view(blocks_.at(at / kBlockBytes)).substr(at % kBlockBytes, ref.size);
}

void TextCache::Set(std::uint32_t number, std::string_view text) {
  constexpr std::size_t kFirstRefs = 1024;
  if (number >= kMostTexts || text.size() > kBlockBytes) {
    return;
  }
  if (blocks_.empty() || blocks_.back().size() + text.size() > kBlockBytes) {
    if (blocks_.size() == kMostBlocks) {
      Clear();
    }
    blocks_.emplace_back().reserve(kBlockBytes);
  }
  if (number >= refs_.size()) {
    refs_.resize(std::min<std::size_t>(
        std::max({kFirstRefs, refs_.size() * 2, std::size_t{number} + 1}), kMostTexts));
  }
  const std::size_t at = ((blocks_.size() - 1) * kBlockBytes) + blocks_.back().size();
  blocks_.back() += text;
  refs_.at(number) = {.at = static_cast<std::uint32_t>(at + 1),
                      .size = static_cast<std::uint32_t>(text.size())};
}

void TextCache::Clear() noexcept {
  refs_.clear();
  blocks_.clear();
}

}  // namespace qi::capture::detail
