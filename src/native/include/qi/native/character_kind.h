#pragma once

#include <cstdint>

namespace qi::native {

enum class CharacterKind : std::uint8_t {
  kOther,   // Punctuation, a symbol, a space, a control character, a surrogate, an unassigned one.
  kLetter,  // Of any script, ideographs included.
  kMark,    // Belongs to the letter before it: an accent, a vowel sign.
  kDigit,   // A decimal digit of any script.
};

struct CharacterFacts {
  CharacterKind kind = CharacterKind::kOther;
  std::uint8_t digit = 0;  // 0 to 9 for kDigit.

  friend bool operator==(const CharacterFacts&, const CharacterFacts&) = default;
};

// The Unicode general category of `character` (u_charType of icu.dll, which the first call loads
// from System32 and the process keeps). Every character is kOther when it does not load.
[[nodiscard]] CharacterFacts FactsOf(char32_t character);

}  // namespace qi::native
