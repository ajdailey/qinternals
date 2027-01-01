#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/utf16.h"
#include "qi/query/filter_text.h"
#include "rule_value.h"

namespace qi::query {
namespace {

// "<count>;", then for each rule "<on|off> <include|exclude> <column> <relation> <value>;". A value
// writes %, ;, code units below 0x20, 0x7F and unpaired surrogates as % and four hexadecimal
// digits.

// In the order of Relation.
constexpr std::array<std::wstring_view, kRelationCount> kRelationWords{
    L"is",   L"is_not",  L"contains", L"not_contains", L"begins",
    L"ends", L"matches", L"less",     L"more"};
constexpr std::array<std::wstring_view, 2> kActionWords{L"include", L"exclude"};
constexpr std::array<std::wstring_view, 2> kStateWords{L"off", L"on"};
constexpr std::size_t kEscapeDigits = 4;

[[nodiscard]] bool MustEscape(const Utf16Character& character) noexcept {
  constexpr char32_t kFirstPrintable = 0x20;
  constexpr char32_t kDelete = 0x7F;
  constexpr char32_t kFirstSurrogate = 0xD800;
  constexpr char32_t kLastSurrogate = 0xDFFF;
  return character.value < kFirstPrintable || character.value == kDelete ||
         character.value == U'%' || character.value == U';' ||
         (character.value >= kFirstSurrogate && character.value <= kLastSurrogate);
}

void AppendEscaped(std::wstring& text, std::wstring_view value) {
  while (!value.empty()) {
    const Utf16Character character = FirstCharacter(value);
    if (MustEscape(character)) {
      std::format_to(std::back_inserter(text), L"%{:04X}",
                     static_cast<std::uint32_t>(character.value));
    } else {
      text.append(value.substr(0, character.units));
    }
    value.remove_prefix(character.units);
  }
}

// The code unit that four hexadecimal digits at the start of `text` write.
[[nodiscard]] std::optional<wchar_t> EscapedUnit(std::wstring_view text) {
  constexpr std::wstring_view kDigits = L"0123456789ABCDEF";
  if (text.size() < kEscapeDigits) {
    return std::nullopt;
  }
  std::size_t unit = 0;
  for (const wchar_t c : text.substr(0, kEscapeDigits)) {
    const std::size_t digit = kDigits.find(c);
    if (digit == std::wstring_view::npos) {
      return std::nullopt;
    }
    unit = unit * kDigits.size() + digit;
  }
  return static_cast<wchar_t>(unit);
}

// The offset in a stored value of the code unit `index` of the value it stores.
[[nodiscard]] std::size_t StoredOffset(std::wstring_view stored, std::size_t index) {
  std::size_t offset = 0;
  for (; index > 0 && offset < stored.size(); --index) {
    offset += stored.at(offset) == L'%' ? kEscapeDigits + 1 : 1;
  }
  return offset;
}

[[nodiscard]] std::unexpected<RuleError> Refuse(RuleProblem problem, std::size_t offset) {
  return std::unexpected(RuleError{.problem = problem, .offset = offset});
}

// Reads one rule's text, whose first code unit is at `start` of the stored form.
class RuleReader {
 public:
  RuleReader(std::wstring_view text, std::size_t start) : text_(text), start_(start) {}

  [[nodiscard]] std::expected<FilterRule, RuleError> Read(const FilterColumns& columns) {
    const std::optional<std::size_t> enabled = Word(kStateWords);
    const std::optional<std::size_t> action = enabled ? Word(kActionWords) : std::nullopt;
    if (!action) {
      return Refuse(RuleProblem::kBadForm, offset());
    }
    const std::size_t space = text_.find(L' ', at_);
    if (space == std::wstring_view::npos) {
      return Refuse(RuleProblem::kBadForm, offset());
    }
    const FilterColumn* const column = columns.Find(text_.substr(at_, space - at_));
    if (column == nullptr) {
      return Refuse(RuleProblem::kUnknownColumn, offset());
    }
    at_ = space + 1;
    relation_ = offset();
    const std::optional<std::size_t> relation = Word(kRelationWords);
    if (!relation) {
      return Refuse(RuleProblem::kBadForm, offset());
    }
    FilterRule rule{.column = column->id,
                    .relation = static_cast<Relation>(*relation),
                    .value = {},
                    .action = static_cast<RuleAction>(*action),
                    .enabled = *enabled != 0};
    for (std::size_t at = at_; at < text_.size(); ++at) {
      wchar_t unit = text_.at(at);
      if (unit == L'%') {
        const std::optional<wchar_t> escaped = EscapedUnit(text_.substr(at + 1));
        if (!escaped) {
          return Refuse(RuleProblem::kBadEscape, start_ + at);
        }
        unit = *escaped;
        at += kEscapeDigits;
      } else if (const Utf16Character character = FirstCharacter(text_.substr(at));
                 MustEscape(character)) {
        return Refuse(RuleProblem::kBadForm, start_ + at);
      } else if (character.units > 1) {
        rule.value.push_back(unit);
        unit = text_.at(++at);
      }
      rule.value.push_back(unit);
    }
    return rule;
  }

  // `error`, found in the value of the rule that was read, with its offset in the stored form.
  [[nodiscard]] RuleError Placed(RuleError error) const {
    error.offset = error.problem == RuleProblem::kRelationNotAllowed
                       ? relation_
                       : offset() + StoredOffset(text_.substr(at_), error.offset);
    return error;
  }

 private:
  [[nodiscard]] std::size_t offset() const noexcept { return start_ + at_; }

  // The index in `words` of the word at the reader, which moves past it and the space after it.
  [[nodiscard]] std::optional<std::size_t> Word(std::span<const std::wstring_view> words) {
    const std::size_t space = text_.find(L' ', at_);
    const auto found = space == std::wstring_view::npos
                           ? words.end()
                           : std::ranges::find(words, text_.substr(at_, space - at_));
    if (found == words.end()) {
      return std::nullopt;
    }
    at_ = space + 1;
    return static_cast<std::size_t>(std::distance(words.begin(), found));
  }

  std::wstring_view text_;
  std::size_t start_;
  std::size_t at_ = 0;
  std::size_t relation_ = 0;
};

// The number of rules at the start of `text`, before `end`.
[[nodiscard]] std::expected<std::size_t, RuleError> CountOf(std::wstring_view text,
                                                            std::size_t end) {
  constexpr std::size_t kBase = 10;
  std::size_t count = 0;
  for (std::size_t at = 0; at < end; ++at) {
    const wchar_t digit = text.at(at);
    if (digit < L'0' || digit > L'9') {
      return Refuse(RuleProblem::kBadForm, at);
    }
    count = count * kBase + static_cast<std::size_t>(digit - L'0');
    if (count > kMaxRules) {
      return Refuse(RuleProblem::kTooManyRules, 0);
    }
  }
  if (end == 0) {
    return Refuse(RuleProblem::kBadForm, 0);
  }
  return count;
}

}  // namespace

std::expected<std::wstring, RuleError> detail::StoredForm(const FilterColumns& columns,
                                                          const RuleSet& rules) {
  std::wstring text = std::to_wstring(rules.size()) + L";";
  for (std::size_t index = 0; index < rules.size(); ++index) {
    const FilterRule& rule = rules.at(index);
    if (const auto checked = CheckShape(columns, rule); !checked) {
      RuleError error = checked.error();
      error.rule = index;
      return std::unexpected(error);
    }
    std::format_to(std::back_inserter(text), L"{} {} {} {} ", kStateWords.at(rule.enabled ? 1 : 0),
                   kActionWords.at(static_cast<std::size_t>(rule.action)),
                   columns.Find(rule.column)->name,
                   kRelationWords.at(static_cast<std::size_t>(rule.relation)));
    AppendEscaped(text, rule.value);
    text.push_back(L';');
    if (text.size() > kMaxStoredLength) {
      return std::unexpected(RuleError{.problem = RuleProblem::kSetTooLarge, .rule = index});
    }
  }
  return text;
}

std::expected<std::wstring, RuleError> FormatStoredRules(const FilterColumns& columns,
                                                         const RuleSet& rules) {
  if (const auto checked = CheckRules(columns, rules); !checked) {
    return std::unexpected(checked.error());
  }
  return detail::StoredForm(columns, rules);
}

std::expected<void, RuleError> CheckRules(const FilterColumns& columns, const RuleSet& rules) {
  const auto operands = detail::CheckedOperands(columns, rules, nullptr);
  if (!operands) {
    return std::unexpected(operands.error());
  }
  return {};
}

std::expected<RuleSet, RuleError> ParseStoredRules(const FilterColumns& columns,
                                                   std::wstring_view text) {
  if (text.size() > kMaxStoredLength) {
    return Refuse(RuleProblem::kSetTooLarge, kMaxStoredLength);
  }
  std::size_t end = text.find(L';');
  const std::expected<std::size_t, RuleError> count = CountOf(text, std::min(end, text.size()));
  if (!count) {
    return std::unexpected(count.error());
  }
  RuleSet rules;
  std::vector<RuleReader> readers;
  while (end != std::wstring_view::npos && rules.size() < *count) {
    const std::size_t start = end + 1;
    end = text.find(L';', start);
    if (end == std::wstring_view::npos) {
      break;
    }
    RuleReader reader(text.substr(start, end - start), start);
    std::expected<FilterRule, RuleError> rule = reader.Read(columns);
    if (!rule) {
      rule.error().rule = rules.size();
      return std::unexpected(rule.error());
    }
    rules.push_back(*std::move(rule));
    readers.push_back(reader);
  }
  if (end == std::wstring_view::npos) {
    return Refuse(RuleProblem::kCutShort, text.size());
  }
  if (end + 1 != text.size()) {
    return Refuse(RuleProblem::kBadForm, end + 1);
  }
  const auto operands = detail::CheckedOperands(columns, rules, nullptr);
  if (!operands) {
    // Only a rule can be at fault here: the count is checked, and what StoredForm writes is no
    // longer than `text`.
    return std::unexpected(readers.at(operands.error().rule.value_or(0)).Placed(operands.error()));
  }
  return rules;
}

}  // namespace qi::query
