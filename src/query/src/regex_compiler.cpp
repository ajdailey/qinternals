#include "regex_compiler.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/query/regex.h"

namespace qi::query {
namespace {

constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();
constexpr std::size_t kBitsPerWord = 64;
constexpr std::size_t kClassWords = kCaseTableSize / kBitsPerWord;
constexpr std::uint32_t kUnbounded = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint32_t kDecimal = 10;
constexpr wchar_t kLastUnit = 0xFFFF;

// The bounds of a quantifier; kUnbounded for none.
struct Repeat {
  std::uint32_t low = 0;
  std::uint32_t high = 0;
};

// An inclusive range of code units in a bracket expression or class escape.
struct Range {
  wchar_t first;
  wchar_t last;
};

constexpr std::array kDigits{Range{.first = L'0', .last = L'9'}};
constexpr std::array kWord{Range{.first = L'0', .last = L'9'}, Range{.first = L'A', .last = L'Z'},
                           Range{.first = L'_', .last = L'_'}, Range{.first = L'a', .last = L'z'}};
constexpr std::array kSpace{Range{.first = L'\t', .last = L'\r'},
                            Range{.first = L' ', .last = L' '}};

[[nodiscard]] bool IsAsciiAlphanumeric(wchar_t unit) noexcept {
  return (unit >= L'0' && unit <= L'9') || (unit >= L'A' && unit <= L'Z') ||
         (unit >= L'a' && unit <= L'z');
}

// The control character of `\t \n \r \f \v`; nullopt for another letter.
[[nodiscard]] std::optional<wchar_t> ControlEscape(wchar_t letter) noexcept {
  switch (letter) {
    case L't':
      return L'\t';
    case L'n':
      return L'\n';
    case L'r':
      return L'\r';
    case L'f':
      return L'\f';
    case L'v':
      return L'\v';
    default:
      return std::nullopt;
  }
}

// The ranges of `\d \w \s` (any case) and whether the escape negates them; nullopt otherwise.
struct ClassEscape {
  std::vector<Range> ranges;
  bool negated = false;
};

[[nodiscard]] std::optional<ClassEscape> ClassOfEscape(wchar_t letter) {
  const auto make = [](std::span<const Range> ranges, bool negated) {
    return ClassEscape{.ranges = std::vector<Range>(ranges.begin(), ranges.end()),
                       .negated = negated};
  };
  switch (letter) {
    case L'd':
    case L'D':
      return make(kDigits, letter == L'D');
    case L'w':
    case L'W':
      return make(kWord, letter == L'W');
    case L's':
    case L'S':
      return make(kSpace, letter == L'S');
    default:
      return std::nullopt;
  }
}

}  // namespace

// Compiles a pattern straight into the program: each construct is a contiguous block of
// instructions whose exit is the instruction after its end, and every target is relative, so a
// block moves or copies without changes. A quantifier inserts a split before its block, and a
// group's alternation inserts a split before each alternative and a jump after it.
class RegexCompiler {
 public:
  RegexCompiler(std::wstring_view pattern, std::shared_ptr<const CaseTable> fold)
      : pattern_(pattern) {
    regex_.fold_ = std::move(fold);
  }

  [[nodiscard]] std::expected<Regex, RegexError> Run() {
    if (pattern_.size() > kMaxPatternLength) {
      return std::unexpected(Problem(RegexProblem::kTooLarge, kMaxPatternLength));
    }
    frames_.push_back(Frame{});
    while (pos_ < pattern_.size()) {
      if (std::optional<RegexError> error = Step()) {
        return std::unexpected(*error);
      }
    }
    if (frames_.size() > 1) {
      return std::unexpected(
          Problem(RegexProblem::kUnbalancedParenthesis, frames_.back().open_offset));
    }
    if (std::optional<RegexError> error = CloseAlternatives(frames_.back())) {
      return std::unexpected(*error);
    }
    if (std::optional<RegexError> error = Emit(Regex::Instruction{.op = Regex::Op::kMatch})) {
      return std::unexpected(*error);
    }
    return std::move(regex_);
  }

 private:
  struct Frame {
    std::size_t begin = 0;            // The group's first instruction.
    std::vector<std::size_t> starts;  // The first instruction of each later alternative.
    std::size_t atom = kNone;         // The last atom's first instruction; kNone if none.
    bool quantified = false;          // The last atom has a quantifier.
    std::size_t open_offset = 0;      // The '(' in the pattern.
  };

  [[nodiscard]] static RegexError Problem(RegexProblem problem, std::size_t offset) {
    return RegexError{.problem = problem, .offset = offset};
  }

  [[nodiscard]] wchar_t Fold(wchar_t unit) const { return regex_.Fold(unit); }

  [[nodiscard]] std::optional<RegexError> Emit(Regex::Instruction instruction) {
    if (regex_.program_.size() >= kMaxInstructions) {
      return Problem(RegexProblem::kTooLarge, pos_);
    }
    regex_.program_.push_back(instruction);
    return std::nullopt;
  }

  [[nodiscard]] std::optional<RegexError> Insert(std::size_t at, Regex::Instruction instruction) {
    if (regex_.program_.size() >= kMaxInstructions) {
      return Problem(RegexProblem::kTooLarge, pos_);
    }
    regex_.program_.insert(regex_.program_.begin() + static_cast<std::ptrdiff_t>(at), instruction);
    return std::nullopt;
  }

  [[nodiscard]] static Regex::Instruction Split(std::size_t first, std::size_t second) {
    return Regex::Instruction{.op = Regex::Op::kSplit,
                              .x = static_cast<std::int32_t>(first),
                              .y = static_cast<std::int32_t>(second)};
  }

  [[nodiscard]] static Regex::Instruction Jump(std::int64_t offset) {
    return Regex::Instruction{.op = Regex::Op::kJump, .x = static_cast<std::int32_t>(offset)};
  }

  // Emits a one-instruction atom.
  [[nodiscard]] std::optional<RegexError> Atom(Regex::Instruction instruction) {
    Frame& frame = frames_.back();
    frame.atom = regex_.program_.size();
    frame.quantified = false;
    return Emit(instruction);
  }

  // Emits an anchor, which takes no quantifier.
  [[nodiscard]] std::optional<RegexError> Anchor(Regex::Op op) {
    frames_.back().atom = kNone;
    return Emit(Regex::Instruction{.op = op});
  }

  // Sets the bits of code units [first, last] in `bits`.
  static void SetRange(Regex::ClassBits& bits, wchar_t first, wchar_t last) {
    auto unit = static_cast<std::size_t>(first);
    const auto end = static_cast<std::size_t>(last) + 1;
    while (unit < end) {
      const std::size_t word = unit / kBitsPerWord;
      const std::size_t low = unit % kBitsPerWord;
      const std::size_t count = std::min(kBitsPerWord - low, end - unit);
      const std::uint64_t mask =
          count == kBitsPerWord ? ~std::uint64_t{0} : ((std::uint64_t{1} << count) - 1) << low;
      bits.at(word) |= mask;
      unit += count;
    }
  }

  [[nodiscard]] std::optional<RegexError> ClassAtom(const std::vector<Range>& ranges,
                                                    bool negated) {
    if (regex_.classes_.size() >= kMaxClasses) {
      return Problem(RegexProblem::kTooLarge, pos_);
    }
    // The members as given, a word at a time per range, then folded in one pass over the code
    // space: the cost is bounded by the pattern length, not the width of each range.
    Regex::ClassBits raw(kClassWords);
    for (const Range& range : ranges) {
      SetRange(raw, range.first, range.last);
    }
    Regex::ClassBits bits = raw;
    if (regex_.fold_) {
      std::ranges::fill(bits, 0);
      for (std::size_t unit = 0; unit < kCaseTableSize; ++unit) {
        if (((raw.at(unit / kBitsPerWord) >> (unit % kBitsPerWord)) & 1U) != 0) {
          const auto folded = static_cast<std::size_t>(Fold(static_cast<wchar_t>(unit)));
          bits.at(folded / kBitsPerWord) |= std::uint64_t{1} << (folded % kBitsPerWord);
        }
      }
    }
    if (negated) {
      for (std::uint64_t& word : bits) {
        word = ~word;
      }
    }
    regex_.classes_.push_back(std::move(bits));
    return Atom(Regex::Instruction{.op = Regex::Op::kClass,
                                   .cls = static_cast<std::uint32_t>(regex_.classes_.size() - 1)});
  }

  // One construct at pos_.
  [[nodiscard]] std::optional<RegexError> Step() {
    const std::size_t at = pos_;
    const wchar_t unit = pattern_.at(pos_++);
    switch (unit) {
      case L'(':
        return OpenGroup(at);
      case L')':
        return CloseGroup(at);
      case L'|': {
        Frame& frame = frames_.back();
        frame.starts.push_back(regex_.program_.size());
        frame.atom = kNone;
        return std::nullopt;
      }
      case L'^':
        return Anchor(Regex::Op::kBegin);
      case L'$':
        return Anchor(Regex::Op::kEnd);
      case L'.':
        return Atom(Regex::Instruction{.op = Regex::Op::kAny});
      case L'[':
        return Bracket(at);
      case L'\\':
        return Escape(at);
      case L'*':
        return Quantify(at, Repeat{.low = 0, .high = kUnbounded});
      case L'+':
        return Quantify(at, Repeat{.low = 1, .high = kUnbounded});
      case L'?':
        return Quantify(at, Repeat{.low = 0, .high = 1});
      case L'{':
        return Braces(at);
      default:
        return Atom(Regex::Instruction{.op = Regex::Op::kChar, .ch = Fold(unit)});
    }
  }

  [[nodiscard]] std::optional<RegexError> OpenGroup(std::size_t at) {
    if (pos_ < pattern_.size() && pattern_.at(pos_) == L'?') {
      if (pos_ + 1 >= pattern_.size() || pattern_.at(pos_ + 1) != L':') {
        return Problem(RegexProblem::kUnsupportedGroup, at);
      }
      pos_ += 2;
    }
    if (frames_.size() > kMaxGroupDepth) {
      return Problem(RegexProblem::kTooDeep, at);
    }
    frames_.push_back(Frame{.begin = regex_.program_.size(),
                            .starts = {},
                            .atom = kNone,
                            .quantified = false,
                            .open_offset = at});
    return std::nullopt;
  }

  [[nodiscard]] std::optional<RegexError> CloseGroup(std::size_t at) {
    if (frames_.size() <= 1) {
      return Problem(RegexProblem::kUnbalancedParenthesis, at);
    }
    if (std::optional<RegexError> error = CloseAlternatives(frames_.back())) {
      return error;
    }
    const std::size_t begin = frames_.back().begin;
    frames_.pop_back();
    frames_.back().atom = begin;
    frames_.back().quantified = false;
    return std::nullopt;
  }

  // Joins the frame's alternatives, left to right: split before the joined block, jump after it.
  [[nodiscard]] std::optional<RegexError> CloseAlternatives(Frame& frame) {
    std::vector<std::size_t>& starts = frame.starts;
    for (std::size_t i = 0; i < starts.size(); ++i) {
      const std::size_t next = i + 1 < starts.size() ? starts.at(i + 1) : regex_.program_.size();
      const std::size_t joined = starts.at(i) - frame.begin;
      const std::size_t length = next - starts.at(i);
      if (std::optional<RegexError> error =
              Insert(starts.at(i), Jump(static_cast<std::int64_t>(length) + 1))) {
        return error;
      }
      if (std::optional<RegexError> error = Insert(frame.begin, Split(1, joined + 2))) {
        return error;
      }
      for (std::size_t j = i + 1; j < starts.size(); ++j) {
        starts.at(j) += 2;
      }
    }
    starts.clear();
    return std::nullopt;
  }

  // {m}, {m,} or {m,n} after an atom.
  [[nodiscard]] std::optional<RegexError> Braces(std::size_t at) {
    const auto number = [this]() -> std::optional<std::uint32_t> {
      std::uint32_t value = 0;
      const std::size_t start = pos_;
      while (pos_ < pattern_.size() && pattern_.at(pos_) >= L'0' && pattern_.at(pos_) <= L'9') {
        value = (value * kDecimal) + static_cast<std::uint32_t>(pattern_.at(pos_) - L'0');
        if (value > kMaxRepeat) {
          return std::nullopt;
        }
        ++pos_;
      }
      return pos_ == start ? std::nullopt : std::optional<std::uint32_t>(value);
    };
    const std::optional<std::uint32_t> low = number();
    if (!low) {
      return Problem(RegexProblem::kBadRepeat, at);
    }
    std::uint32_t high = *low;
    if (pos_ < pattern_.size() && pattern_.at(pos_) == L',') {
      ++pos_;
      if (pos_ < pattern_.size() && pattern_.at(pos_) == L'}') {
        high = kUnbounded;
      } else {
        const std::optional<std::uint32_t> bound = number();
        if (!bound || *bound < *low) {
          return Problem(RegexProblem::kBadRepeat, at);
        }
        high = *bound;
      }
    }
    if (pos_ >= pattern_.size() || pattern_.at(pos_) != L'}') {
      return Problem(RegexProblem::kBadRepeat, at);
    }
    ++pos_;
    return Quantify(at, Repeat{.low = *low, .high = high});
  }

  // Applies `repeat` to the frame's last atom.
  [[nodiscard]] std::optional<RegexError> Quantify(std::size_t at, Repeat repeat) {
    const std::uint32_t low = repeat.low;
    const std::uint32_t high = repeat.high;
    Frame& frame = frames_.back();
    if (frame.atom == kNone || frame.quantified) {
      return Problem(RegexProblem::kNothingToRepeat, at);
    }
    frame.quantified = true;
    if (pos_ < pattern_.size() && pattern_.at(pos_) == L'?') {
      ++pos_;  // Lazy: the same yes-or-no answer.
    }
    std::vector<Regex::Instruction>& program = regex_.program_;
    const std::size_t begin = frame.atom;
    const std::vector<Regex::Instruction> block(
        program.begin() + static_cast<std::ptrdiff_t>(begin), program.end());
    const std::size_t length = block.size();
    const std::size_t copies = high == kUnbounded ? std::size_t{low} + 1 : std::size_t{high};
    if (begin + (copies * (length + 2)) > kMaxInstructions) {
      return Problem(RegexProblem::kTooLarge, at);
    }
    program.resize(begin);
    for (std::uint32_t i = 0; i < low; ++i) {
      program.insert(program.end(), block.begin(), block.end());
    }
    if (high == kUnbounded) {
      // Split to the body or past the loop; the jump returns to the split.
      program.push_back(Split(1, length + 2));
      program.insert(program.end(), block.begin(), block.end());
      program.push_back(Jump(-static_cast<std::int64_t>(length) - 1));
    } else {
      for (std::uint32_t i = low; i < high; ++i) {
        program.push_back(Split(1, length + 1));
        program.insert(program.end(), block.begin(), block.end());
      }
    }
    return std::nullopt;
  }

  // A code unit of a bracket expression, with its escape; a class escape fills `escape`.
  struct BracketItem {
    wchar_t unit = L'\0';
    std::optional<ClassEscape> escape;
  };

  [[nodiscard]] std::expected<BracketItem, RegexError> BracketUnit(std::size_t open) {
    if (pos_ >= pattern_.size()) {
      return std::unexpected(Problem(RegexProblem::kUnbalancedBracket, open));
    }
    const wchar_t unit = pattern_.at(pos_++);
    if (unit != L'\\') {
      return BracketItem{.unit = unit, .escape = std::nullopt};
    }
    if (pos_ >= pattern_.size()) {
      return std::unexpected(Problem(RegexProblem::kBadEscape, pos_ - 1));
    }
    const wchar_t letter = pattern_.at(pos_++);
    if (std::optional<ClassEscape> escape = ClassOfEscape(letter)) {
      return BracketItem{.unit = L'\0', .escape = std::move(escape)};
    }
    if (const std::optional<wchar_t> control = ControlEscape(letter)) {
      return BracketItem{.unit = *control, .escape = std::nullopt};
    }
    if (IsAsciiAlphanumeric(letter)) {
      return std::unexpected(Problem(RegexProblem::kBadEscape, pos_ - 2));
    }
    return BracketItem{.unit = letter, .escape = std::nullopt};
  }

  // A bracket expression from after its '['.
  [[nodiscard]] std::optional<RegexError> Bracket(std::size_t open) {
    bool negated = false;
    if (pos_ < pattern_.size() && pattern_.at(pos_) == L'^') {
      negated = true;
      ++pos_;
    }
    std::vector<Range> ranges;
    bool first = true;
    for (;;) {
      if (pos_ >= pattern_.size()) {
        return Problem(RegexProblem::kUnbalancedBracket, open);
      }
      if (pattern_.at(pos_) == L']' && !first) {
        ++pos_;
        break;
      }
      first = false;
      const std::size_t item_at = pos_;
      std::expected<BracketItem, RegexError> item = BracketUnit(open);
      if (!item) {
        return item.error();
      }
      if (item->escape) {
        if (item->escape->negated) {
          // A negated escape inside brackets: its complement, as ranges.
          std::vector<Range> inside = item->escape->ranges;
          std::uint32_t next = 0;
          for (const Range& range : inside) {
            if (static_cast<std::uint32_t>(range.first) > next) {
              ranges.push_back(Range{.first = static_cast<wchar_t>(next),
                                     .last = static_cast<wchar_t>(range.first - 1)});
            }
            next = static_cast<std::uint32_t>(range.last) + 1;
          }
          ranges.push_back(Range{.first = static_cast<wchar_t>(next), .last = kLastUnit});
        } else {
          ranges.insert(ranges.end(), item->escape->ranges.begin(), item->escape->ranges.end());
        }
        continue;
      }
      if (pos_ + 1 < pattern_.size() && pattern_.at(pos_) == L'-' &&
          pattern_.at(pos_ + 1) != L']') {
        ++pos_;
        std::expected<BracketItem, RegexError> last = BracketUnit(open);
        if (!last) {
          return last.error();
        }
        if (last->escape || last->unit < item->unit) {
          return Problem(RegexProblem::kBadRange, item_at);
        }
        ranges.push_back(Range{.first = item->unit, .last = last->unit});
        continue;
      }
      ranges.push_back(Range{.first = item->unit, .last = item->unit});
    }
    return ClassAtom(ranges, negated);
  }

  // An escape outside brackets, from after its backslash.
  [[nodiscard]] std::optional<RegexError> Escape(std::size_t at) {
    if (pos_ >= pattern_.size()) {
      return Problem(RegexProblem::kBadEscape, at);
    }
    const wchar_t letter = pattern_.at(pos_++);
    if (std::optional<ClassEscape> escape = ClassOfEscape(letter)) {
      return ClassAtom(escape->ranges, escape->negated);
    }
    if (const std::optional<wchar_t> control = ControlEscape(letter)) {
      return Atom(Regex::Instruction{.op = Regex::Op::kChar, .ch = Fold(*control)});
    }
    if (IsAsciiAlphanumeric(letter)) {
      return Problem(RegexProblem::kBadEscape, at);
    }
    return Atom(Regex::Instruction{.op = Regex::Op::kChar, .ch = Fold(letter)});
  }

  std::wstring_view pattern_;
  std::size_t pos_ = 0;
  std::vector<Frame> frames_;
  Regex regex_;
};

std::expected<Regex, RegexError> CompilePattern(std::wstring_view pattern,
                                                std::shared_ptr<const CaseTable> fold) {
  return RegexCompiler(pattern, std::move(fold)).Run();
}

}  // namespace qi::query
