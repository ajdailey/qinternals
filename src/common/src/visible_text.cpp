#include "qi/common/visible_text.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace qi {
namespace {

struct Range {
  char32_t first;
  char32_t last;
};

// Shown by no font, or only by an effect on the text around them. In order.
constexpr std::array kHidden{
    Range{.first = 0x0000, .last = 0x001F},    // C0 controls.
    Range{.first = 0x007F, .last = 0x009F},    // DEL and the C1 controls.
    Range{.first = 0x00AD, .last = 0x00AD},    // Soft hyphen.
    Range{.first = 0x034F, .last = 0x034F},    // Combining grapheme joiner.
    Range{.first = 0x061C, .last = 0x061C},    // Arabic letter mark.
    Range{.first = 0x115F, .last = 0x1160},    // Hangul fillers.
    Range{.first = 0x17B4, .last = 0x17B5},    // Khmer inherent vowels.
    Range{.first = 0x200E, .last = 0x200F},    // Direction marks.
    Range{.first = 0x2028, .last = 0x202E},    // Line and paragraph separators, direction.
    Range{.first = 0x2060, .last = 0x206F},    // Word joiner, invisible operators, isolates.
    Range{.first = 0x3164, .last = 0x3164},    // Hangul filler.
    Range{.first = 0xD800, .last = 0xDFFF},    // Unpaired surrogates.
    Range{.first = 0xFEFF, .last = 0xFEFF},    // Byte order mark.
    Range{.first = 0xFFA0, .last = 0xFFA0},    // Halfwidth Hangul filler.
    Range{.first = 0xFFF0, .last = 0xFFFC},    // Annotation marks, the object replacement.
    Range{.first = 0xFFFE, .last = 0xFFFF},    // No characters.
    Range{.first = 0x1BCA0, .last = 0x1BCA3},  // Shorthand format controls.
    Range{.first = 0x1D173, .last = 0x1D17A},  // Musical format controls.
    Range{.first = 0xE0000, .last = 0xE0FFF},  // Tags, ideographic variation selectors.
};

// Shown or hidden by their neighbors.
constexpr Range kJoiners{.first = 0x200B, .last = 0x200D};
constexpr char32_t kEmojiJoiner = 0x200D;
constexpr Range kMongolianSelectors{.first = 0x180B, .last = 0x180F};
constexpr Range kSelectors{.first = 0xFE00, .last = 0xFE0F};
constexpr char32_t kEmojiSelector = 0xFE0F;
constexpr Range kIdeographSelectors{.first = 0xE0100, .last = 0xE01EF};

constexpr std::array kJoinedScripts{
    Range{.first = 0x0600, .last = 0x109F},    // Arabic to Myanmar.
    Range{.first = 0x1780, .last = 0x18AF},    // Khmer, Mongolian.
    Range{.first = 0x1900, .last = 0x1CFF},    // Limbu to the Vedic signs.
    Range{.first = 0xA800, .last = 0xABFF},    // Syloti Nagri to Meetei Mayek.
    Range{.first = 0xFB50, .last = 0xFDFF},    // Arabic presentation forms.
    Range{.first = 0xFE70, .last = 0xFEFC},    // Arabic presentation forms.
    Range{.first = 0x10A00, .last = 0x11FFF},  // Kharoshthi to Tamil Supplement.
};

constexpr std::array kEmoji{
    Range{.first = 0x00A9, .last = 0x00A9},
    Range{.first = 0x00AE, .last = 0x00AE},
    Range{.first = 0x2100, .last = 0x2BFF},
    Range{.first = 0x1F000, .last = 0x1FAFF},
};

// Characters with variants that a selector of kSelectors chooses, besides the emoji.
constexpr std::array kVaried{
    Range{.first = 0x1000, .last = 0x109F},    // Myanmar.
    Range{.first = 0x203C, .last = 0x203C},    // Double exclamation mark.
    Range{.first = 0x2049, .last = 0x2049},    // Exclamation question mark.
    Range{.first = 0x3001, .last = 0xD7FF},    // CJK and what follows it.
    Range{.first = 0xF900, .last = 0xFAFF},    // Compatibility ideographs.
    Range{.first = 0xFF01, .last = 0xFF9F},    // Full-width forms.
    Range{.first = 0x10000, .last = 0x3FFFF},  // Further scripts and ideographs.
};

constexpr std::array kIdeographs{
    Range{.first = 0x3400, .last = 0x9FFF},
    Range{.first = 0xF900, .last = 0xFAFF},
    Range{.first = 0x20000, .last = 0x3FFFF},
};

constexpr Range kMongolian{.first = 0x1810, .last = 0x18AF};
constexpr Range kHighSurrogates{.first = 0xD800, .last = 0xDBFF};
constexpr Range kLowSurrogates{.first = 0xDC00, .last = 0xDFFF};

[[nodiscard]] constexpr bool Has(const Range& range, char32_t c) noexcept {
  return c >= range.first && c <= range.last;
}

[[nodiscard]] constexpr bool Has(std::span<const Range> ranges, char32_t c) noexcept {
  return std::ranges::any_of(ranges, [c](const Range& range) { return Has(range, c); });
}

[[nodiscard]] constexpr bool IsPlain(wchar_t c) noexcept {
  constexpr Range kPlain{.first = 0x20, .last = 0x7E};
  return Has(kPlain, static_cast<char32_t>(c));
}

struct Character {
  char32_t value = 0;
  std::size_t units = 0;  // 0 at the end of the text.
};

// The first character of `text`; an unpaired surrogate is one of its own.
[[nodiscard]] Character FirstOf(std::span<const wchar_t> text) noexcept {
  if (text.empty()) {
    return {};
  }
  const auto first = static_cast<char32_t>(text.front());
  if (Has(kHighSurrogates, first) && text.size() > 1) {
    const auto second = static_cast<char32_t>(*std::next(text.begin()));
    if (Has(kLowSurrogates, second)) {
      constexpr unsigned kLowBits = 10;
      constexpr char32_t kSupplementary = 0x10000;
      return {.value = kSupplementary + ((first - kHighSurrogates.first) << kLowBits) +
                       (second - kLowSurrogates.first),
              .units = 2};
    }
  }
  return {.value = first, .units = 1};
}

// The units of the flag of England, Scotland or Wales at the start of `text`: a black flag and the
// tags of its region; 0 without one.
[[nodiscard]] std::size_t FlagUnits(std::span<const wchar_t> text) noexcept {
  constexpr char32_t kBlackFlag = 0x1F3F4;
  constexpr char32_t kTags = 0xE0000;  // A tag is this and its ASCII character.
  constexpr std::array<std::u32string_view, 3> kRegions{U"gbeng\x7F", U"gbsct\x7F", U"gbwls\x7F"};
  Character next = FirstOf(text);
  if (next.value != kBlackFlag) {
    return 0;
  }
  for (const std::u32string_view region : kRegions) {
    std::size_t units = next.units;
    const bool matches = std::ranges::all_of(region, [&text, &units](char32_t c) {
      const Character tag = FirstOf(text.subspan(units));
      units += tag.units;
      return tag.value == kTags + c;
    });
    if (matches) {
      return units;
    }
  }
  return 0;
}

struct Neighbors {
  char32_t previous;  // kHiddenMark where a mark took its place.
  char32_t next;
};

[[nodiscard]] bool IsShown(char32_t c, const Neighbors& beside) noexcept {
  if (Has(kJoiners, c)) {
    const bool script = Has(kJoinedScripts, beside.previous) && Has(kJoinedScripts, beside.next) &&
                        !Has(kHidden, beside.next);
    const bool emoji = c == kEmojiJoiner && Has(kEmoji, beside.next) &&
                       (Has(kEmoji, beside.previous) || beside.previous == kEmojiSelector);
    return script || emoji;
  }
  if (Has(kSelectors, c)) {
    constexpr char32_t kKeycap = 0x20E3;
    constexpr std::u32string_view kKeys = U"0123456789#*";
    return Has(kEmoji, beside.previous) || Has(kVaried, beside.previous) ||
           (beside.next == kKeycap && kKeys.contains(beside.previous));
  }
  if (Has(kMongolianSelectors, c)) {
    return Has(kMongolian, beside.previous);
  }
  if (Has(kIdeographSelectors, c)) {
    return Has(kIdeographs, beside.previous);
  }
  return !Has(kHidden, c);
}

}  // namespace

void MarkHidden(std::span<wchar_t> text) noexcept {
  char32_t previous = 0;
  while (!text.empty()) {
    const auto plain =
        static_cast<std::size_t>(std::ranges::find_if_not(text, IsPlain) - text.begin());
    if (plain > 0) {
      previous = static_cast<char32_t>(text.first(plain).back());
      text = text.subspan(plain);
      continue;
    }
    const Character c = FirstOf(text);
    std::size_t units = c.units;
    if (const std::size_t flag = FlagUnits(text); flag > 0) {
      units = flag;
      previous = c.value;
    } else if (IsShown(c.value,
                       {.previous = previous, .next = FirstOf(text.subspan(units)).value})) {
      previous = c.value;
    } else {
      std::ranges::fill(text.first(units), kHiddenMark);
      previous = kHiddenMark;
    }
    text = text.subspan(units);
  }
}

std::wstring VisibleText(std::wstring text) noexcept {
  MarkHidden(text);
  return text;
}

}  // namespace qi
