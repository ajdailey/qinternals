#pragma once

#include <cstddef>
#include <iterator>
#include <span>

namespace qi {

// A character of UTF-16 text and the units it takes.
struct Utf16Character {
  char32_t value = 0;
  std::size_t units = 0;  // 0 at the end of the text.
};

// The first character of `text`; an unpaired surrogate is one of its own.
[[nodiscard]] constexpr Utf16Character FirstCharacter(std::span<const wchar_t> text) noexcept {
  constexpr char32_t kSurrogateMask = 0xFC00;
  constexpr char32_t kHighSurrogate = 0xD800;
  constexpr char32_t kLowSurrogate = 0xDC00;
  constexpr unsigned kLowBits = 10;
  constexpr char32_t kSupplementary = 0x10000;
  if (text.empty()) {
    return {};
  }
  const auto first = static_cast<char32_t>(text.front());
  if ((first & kSurrogateMask) == kHighSurrogate && text.size() > 1) {
    const auto second = static_cast<char32_t>(*std::next(text.begin()));
    if ((second & kSurrogateMask) == kLowSurrogate) {
      return {.value = kSupplementary + ((first - kHighSurrogate) << kLowBits) +
                       (second - kLowSurrogate),
              .units = 2};
    }
  }
  return {.value = first, .units = 1};
}

}  // namespace qi
