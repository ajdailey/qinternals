#include "qi/native/character_kind.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace qi::native {
namespace {

TEST(CharacterKindTest, LettersOfEveryScript) {
  // Latin, Greek, Cyrillic, Arabic, Hindi, Thai, Japanese, its long-vowel sign, Korean, Chinese in
  // and past the first 65,536 characters.
  for (const char32_t letter :
       U"a\u00DC\u03A9\u0416\u0628\u0928\u0E01\u3042\u30FC\uD55C\u4E2D"
       U"\U00020000") {
    if (letter != U'\0') {
      EXPECT_EQ(FactsOf(letter).kind, CharacterKind::kLetter)
          << std::hex << static_cast<std::uint32_t>(letter);
    }
  }
}

TEST(CharacterKindTest, MarksBelongToALetter) {
  EXPECT_EQ(FactsOf(U'\u0308').kind, CharacterKind::kMark);  // Combining diaeresis.
  EXPECT_EQ(FactsOf(U'\u093E').kind, CharacterKind::kMark);  // Hindi vowel sign AA.
  EXPECT_EQ(FactsOf(U'\u0E31').kind, CharacterKind::kMark);  // Thai vowel sign.
}

TEST(CharacterKindTest, DigitsHaveTheirValue) {
  constexpr std::uint8_t kSeven = 7;
  for (const char32_t seven : {U'7', U'\u0667', U'\u096D', U'\uFF17'}) {
    EXPECT_EQ(FactsOf(seven), (CharacterFacts{.kind = CharacterKind::kDigit, .digit = kSeven}));
  }
}

TEST(CharacterKindTest, EverythingElseIsNeither) {
  for (const char32_t other : {U' ', U'-', U'.', U'(', U'\uFF0E', U'\u3002', U'\u202E', U'\u200B',
                               U'\u00B2', U'\U0001F600', static_cast<char32_t>(0xD800)}) {
    EXPECT_EQ(FactsOf(other), CharacterFacts{}) << std::hex << static_cast<std::uint32_t>(other);
  }
}

}  // namespace
}  // namespace qi::native
