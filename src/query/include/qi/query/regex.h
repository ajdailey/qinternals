#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <stop_token>
#include <string_view>
#include <vector>

#include "qi/query/regex_error.h"

namespace qi::query {

// The folded form of each UTF-16 code unit, indexed by code unit: 65,536 entries.
using CaseTable = std::vector<wchar_t>;
inline constexpr std::size_t kCaseTableSize = 0x10000;

// A regular expression matched in time linear in the subject: the compiled program runs as a
// Thompson NFA simulation, iterative, with no backtracking.
//
// Syntax: literals; `.` (any code unit); bracket expressions with ranges, `^` negation and a
// literal `]` first; `\d \w \s` and their negations `\D \W \S` (ASCII, tested after folding); `\t
// \n \r \f \v`; a backslash before any other punctuation for the punctuation itself; `^` and `$`
// anchoring the subject; groups `( )` and `(?: )`; alternation `|`; quantifiers `* + ? {m} {m,}
// {m,n}`, each optionally followed by `?`, which changes nothing in a yes-or-no match. No
// back-references, look-around or capture.
class Regex {
  // A search's working lists (regex.cpp).
  struct Scratch;

 public:
  // Compiles `pattern`. With `fold`, a literal or class matches every code unit of the same folded
  // form (case-insensitive under an upper-case table); `fold` must have kCaseTableSize entries,
  // otherwise std::invalid_argument.
  [[nodiscard]] static std::expected<Regex, RegexError> Compile(
      std::wstring_view pattern, std::shared_ptr<const CaseTable> fold = nullptr);

  // Whether the pattern matches anywhere in `text`. False also when `stop` is requested, which is
  // read every 1,024 code units.
  [[nodiscard]] bool Search(std::wstring_view text, const std::stop_token& stop = {}) const;
  // Search, adding to `entered` each instruction entered: an instruction is entered at most once
  // per position, so at most (text.size() + 1) * instructions() per call.
  [[nodiscard]] bool Search(std::wstring_view text, const std::stop_token& stop,
                            std::size_t& entered) const;

  // A search's working lists, kept from one Search to the next so that a run of searches on one
  // thread allocates once. Not shared between threads.
  class Workspace {
   public:
    Workspace();
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;
    Workspace(Workspace&&) noexcept;
    Workspace& operator=(Workspace&&) noexcept;
    ~Workspace();

   private:
    friend class Regex;
    std::unique_ptr<Scratch> scratch_;
  };

  // Search with the lists in `workspace`.
  [[nodiscard]] bool Search(std::wstring_view text, const std::stop_token& stop,
                            Workspace& workspace) const;

  [[nodiscard]] std::size_t instructions() const noexcept { return program_.size(); }
  // Bracket expressions and class escapes, 8 KiB each, also of a part repeated {0} times.
  [[nodiscard]] std::size_t classes() const noexcept { return classes_.size(); }

  // The program's instruction, public for the compiler in regex.cpp.
  enum class Op : std::uint8_t { kChar, kAny, kClass, kSplit, kJump, kBegin, kEnd, kMatch };
  struct Instruction {
    Op op = Op::kMatch;
    wchar_t ch = L'\0';     // kChar, folded.
    std::int32_t x = 0;     // kSplit, kJump: a target relative to this instruction.
    std::int32_t y = 0;     // kSplit: the second target.
    std::uint32_t cls = 0;  // kClass: an index into classes_.
  };

 private:
  // One bit per code unit, set for each folded member.
  using ClassBits = std::vector<std::uint64_t>;

  // Where a search is: the position in a subject of `size` code units.
  struct Cursor {
    std::size_t pos = 0;
    std::size_t size = 0;
  };
  Regex() = default;
  [[nodiscard]] wchar_t Fold(wchar_t unit) const;
  // Adds `pc` and every instruction it reaches without reading a code unit to `list`, at the
  // cursor's position. True when one of them is kMatch.
  [[nodiscard]] bool Close(std::vector<std::uint32_t>& list, std::uint32_t pc, Cursor cursor,
                           Scratch& scratch) const;
  [[nodiscard]] bool Reads(const Instruction& instruction, wchar_t folded) const;
  [[nodiscard]] bool Run(std::wstring_view text, const std::stop_token& stop,
                         Scratch& scratch) const;

  friend class RegexCompiler;

  std::vector<Instruction> program_;
  std::vector<ClassBits> classes_;
  std::shared_ptr<const CaseTable> fold_;
};

}  // namespace qi::query
