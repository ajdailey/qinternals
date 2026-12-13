#pragma once

#include <cstddef>
#include <cstdint>

namespace qi::query {

// Limits of a pattern Regex compiles.
inline constexpr std::size_t kMaxGroupDepth = 32;       // Nested groups.
inline constexpr std::uint32_t kMaxRepeat = 100;        // A bound of {m,n}.
inline constexpr std::size_t kMaxInstructions = 4096;   // The compiled program.
inline constexpr std::size_t kMaxClasses = 256;         // Bracket expressions and \d \w \s.
inline constexpr std::size_t kMaxPatternLength = 1024;  // Code units.

enum class RegexProblem : std::uint8_t {
  kUnbalancedParenthesis,
  kUnbalancedBracket,
  kNothingToRepeat,   // A quantifier after nothing, an anchor or another quantifier.
  kBadRepeat,         // A malformed {m,n}, n below m, or a bound past kMaxRepeat.
  kBadEscape,         // A backslash at the end, or before a letter or digit with no meaning.
  kBadRange,          // A range whose end is below its start, or is a class.
  kUnsupportedGroup,  // (? other than (?:
  kTooDeep,           // Groups nested past kMaxGroupDepth.
  kTooLarge,          // Past kMaxPatternLength, kMaxInstructions or kMaxClasses.
};
inline constexpr std::size_t kRegexProblemCount = 9;

struct RegexError {
  RegexProblem problem = RegexProblem::kUnbalancedParenthesis;
  std::size_t offset = 0;  // The code unit of the pattern where the problem was found.

  friend bool operator==(const RegexError&, const RegexError&) = default;
};

}  // namespace qi::query
