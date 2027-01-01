#include "rule_value.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "qi/query/filter_text.h"

namespace qi::query {
namespace detail {
namespace {

constexpr std::uint64_t kDecimal = 10;
constexpr std::uint64_t kHexadecimal = 16;
constexpr std::uint64_t kHoursPerDay = 24;
constexpr std::uint64_t kSixty = 60;  // Minutes of an hour, seconds of a minute.
constexpr std::size_t kSecondDecimals = 7;

// The value of a hexadecimal digit; kHexadecimal for another code unit.
[[nodiscard]] std::uint64_t DigitOf(wchar_t unit) noexcept {
  std::uint64_t digit = kHexadecimal;
  if (unit >= L'0' && unit <= L'9') {
    digit = static_cast<std::uint64_t>(unit - L'0');
  } else if (unit >= L'a' && unit <= L'f') {
    digit = static_cast<std::uint64_t>(unit - L'a') + kDecimal;
  } else if (unit >= L'A' && unit <= L'F') {
    digit = static_cast<std::uint64_t>(unit - L'A') + kDecimal;
  }
  return digit;
}

// Reads digits from the front of a value, whose spaces at both ends do not count.
class NumberReader {
 public:
  explicit NumberReader(std::wstring_view value)
      : value_(value.substr(0, value.find_last_not_of(L' ') + 1)),
        offset_(std::min(value_.find_first_not_of(L' '), value_.size())) {}

  [[nodiscard]] std::size_t offset() const noexcept { return offset_; }
  [[nodiscard]] bool AtEnd() const noexcept { return offset_ == value_.size(); }
  [[nodiscard]] bool Take(std::wstring_view text) {
    if (!value_.substr(offset_).starts_with(text)) {
      return false;
    }
    offset_ += text.size();
    return true;
  }
  // Appends a digit to `number`. False, at the digit, when there is none or the number is too
  // large.
  [[nodiscard]] bool TakeDigit(std::uint64_t& number, std::uint64_t base = kDecimal) {
    const std::uint64_t digit = AtEnd() ? base : DigitOf(value_.at(offset_));
    if (digit >= base || number > (std::numeric_limits<std::uint64_t>::max() - digit) / base) {
      return false;
    }
    number = number * base + digit;
    ++offset_;
    return true;
  }
  // The one or two digits of an hour. False, at the first, when it is past 23.
  [[nodiscard]] bool TakeHour(std::uint64_t& hour) {
    const std::size_t start = offset_;
    if (!TakeDigit(hour)) {
      return false;
    }
    static_cast<void>(TakeDigit(hour));
    if (hour >= kHoursPerDay) {
      offset_ = start;
      return false;
    }
    return true;
  }
  // The two digits of a minute or a second. False, at the first, when it is past 59.
  [[nodiscard]] bool TakeSixtieth(std::uint64_t& number) {
    const std::size_t start = offset_;
    if (!TakeDigit(number) || !TakeDigit(number)) {
      return false;
    }
    if (number >= kSixty) {
      offset_ = start;
      return false;
    }
    return true;
  }
  // A point and one to `most` digits, or neither: `number` with `most` decimals appended.
  [[nodiscard]] bool TakeDecimals(std::uint64_t& number, std::size_t most) {
    std::size_t left = most;
    if (most > 0 && Take(L".")) {
      if (!TakeDigit(number)) {
        return false;
      }
      --left;
      while (left > 0 && !AtEnd() && TakeDigit(number)) {
        --left;
      }
    }
    for (; left > 0; --left) {
      if (number > std::numeric_limits<std::uint64_t>::max() / kDecimal) {
        return false;
      }
      number *= kDecimal;
    }
    return AtEnd();
  }

 private:
  std::wstring_view value_;
  std::size_t offset_;
};

[[nodiscard]] bool ReadNumber(NumberReader& reader, std::size_t decimals, std::uint64_t& number) {
  const std::uint64_t base =
      decimals == 0 && (reader.Take(L"0x") || reader.Take(L"0X")) ? kHexadecimal : kDecimal;
  if (!reader.TakeDigit(number, base)) {
    return false;
  }
  while (reader.TakeDigit(number, base)) {
  }
  return reader.TakeDecimals(number, decimals);
}

[[nodiscard]] bool ReadTime(NumberReader& reader, std::uint64_t& number) {
  std::uint64_t hours = 0;
  std::uint64_t minutes = 0;
  std::uint64_t seconds = 0;
  if (!reader.TakeHour(hours) || !reader.Take(L":") || !reader.TakeSixtieth(minutes)) {
    return false;
  }
  const bool has_seconds = reader.Take(L":");
  if (has_seconds ? !reader.TakeSixtieth(seconds) : !reader.AtEnd()) {
    return false;
  }
  number = (hours * kSixty + minutes) * kSixty + seconds;
  return reader.TakeDecimals(number, kSecondDecimals);
}

// `fraction`, of `digits` digits, as a point and its digits without the zeros at the end.
[[nodiscard]] std::wstring DecimalsText(std::uint64_t fraction, std::size_t digits) {
  if (fraction == 0) {
    return {};
  }
  std::wstring text = std::format(L".{:0{}}", fraction, digits);
  text.erase(text.find_last_not_of(L'0') + 1);
  return text;
}

[[nodiscard]] std::uint64_t PowerOfTen(std::size_t exponent) noexcept {
  std::uint64_t power = 1;
  for (; exponent > 0; --exponent) {
    power *= kDecimal;
  }
  return power;
}

[[nodiscard]] bool Compares(Relation relation) noexcept {
  return relation == Relation::kIs || relation == Relation::kIsNot;
}

}  // namespace

std::expected<std::uint64_t, RuleError> ParseNumber(const FilterColumn& column,
                                                    std::wstring_view value) {
  NumberReader reader(value);
  const bool time = column.kind == ColumnKind::kTimeOfDay;
  std::uint64_t number = 0;
  if (time ? ReadTime(reader, number) : ReadNumber(reader, column.decimals, number)) {
    return number;
  }
  return std::unexpected(
      RuleError{.problem = time ? RuleProblem::kBadTime : RuleProblem::kBadNumber,
                .offset = reader.offset()});
}

std::expected<void, RuleError> CheckShape(const FilterColumns& columns, const FilterRule& rule) {
  const FilterColumn* const column = columns.Find(rule.column);
  if (column == nullptr) {
    return std::unexpected(RuleError{.problem = RuleProblem::kUnknownColumn});
  }
  if (!column->relations.Has(rule.relation)) {
    return std::unexpected(RuleError{.problem = RuleProblem::kRelationNotAllowed});
  }
  if (rule.value.empty() && (column->kind != ColumnKind::kText || !Compares(rule.relation))) {
    return std::unexpected(RuleError{.problem = RuleProblem::kNoValue});
  }
  if (rule.value.size() > kMaxValueLength) {
    return std::unexpected(
        RuleError{.problem = RuleProblem::kValueTooLong, .offset = kMaxValueLength});
  }
  return {};
}

std::expected<RuleOperand, RuleError> CheckedOperand(const FilterColumns& columns,
                                                     const FilterRule& rule,
                                                     const std::shared_ptr<const CaseTable>& fold) {
  if (const auto checked = CheckShape(columns, rule); !checked) {
    return std::unexpected(checked.error());
  }
  const FilterColumn& column = *columns.Find(rule.column);
  if (rule.relation == Relation::kLessThan || rule.relation == Relation::kMoreThan ||
      (Compares(rule.relation) && column.kind != ColumnKind::kText)) {
    return ParseNumber(column, rule.value);
  }
  if (rule.relation != Relation::kMatches) {
    return TextOperand{};
  }
  std::expected<Regex, RegexError> regex = Regex::Compile(rule.value, fold);
  if (!regex) {
    return std::unexpected(RuleError{.problem = RuleProblem::kBadPattern,
                                     .offset = regex.error().offset,
                                     .pattern = regex.error().problem});
  }
  return *std::move(regex);
}

std::expected<std::vector<RuleOperand>, RuleError> CheckedOperands(
    const FilterColumns& columns, const RuleSet& rules,
    const std::shared_ptr<const CaseTable>& fold) {
  if (rules.size() > kMaxRules) {
    return std::unexpected(RuleError{.problem = RuleProblem::kTooManyRules, .rule = kMaxRules});
  }
  if (const auto stored = StoredForm(columns, rules); !stored) {
    return std::unexpected(stored.error());
  }
  std::vector<RuleOperand> operands;
  operands.reserve(rules.size());
  std::size_t instructions = 0;
  std::size_t classes = 0;
  for (const FilterRule& rule : rules) {
    std::expected<RuleOperand, RuleError> operand = CheckedOperand(columns, rule, fold);
    if (operand) {
      if (const Regex* const regex = std::get_if<Regex>(&*operand)) {
        instructions += regex->instructions();
        classes += regex->classes();
      }
      if (instructions > kMaxSetInstructions || classes > kMaxSetClasses) {
        operand = std::unexpected(RuleError{.problem = RuleProblem::kPatternsTooLarge});
      }
    }
    if (!operand) {
      operand.error().rule = operands.size();
      return std::unexpected(operand.error());
    }
    operands.push_back(*std::move(operand));
  }
  return operands;
}

}  // namespace detail

std::expected<void, RuleError> CheckRule(const FilterColumns& columns, const FilterRule& rule) {
  const auto operand = detail::CheckedOperand(columns, rule, nullptr);
  if (!operand) {
    return std::unexpected(operand.error());
  }
  return {};
}

std::wstring NumberText(const FilterColumn& column, std::uint64_t number) {
  if (column.kind != ColumnKind::kTimeOfDay) {
    const std::uint64_t scale = detail::PowerOfTen(column.decimals);
    return std::to_wstring(number / scale) + detail::DecimalsText(number % scale, column.decimals);
  }
  const std::uint64_t scale = detail::PowerOfTen(detail::kSecondDecimals);
  const std::uint64_t seconds = number / scale;
  const std::uint64_t minutes = seconds / detail::kSixty;
  if (minutes / detail::kSixty >= detail::kHoursPerDay) {
    throw std::invalid_argument("NumberText: a time past the end of a day");
  }
  return std::format(L"{:02}:{:02}:{:02}", minutes / detail::kSixty, minutes % detail::kSixty,
                     seconds % detail::kSixty) +
         detail::DecimalsText(number % scale, detail::kSecondDecimals);
}

}  // namespace qi::query
