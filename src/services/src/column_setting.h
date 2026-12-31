#pragma once

// What the settings of the lists with a column chooser share: a value by its name in
// qinternals.conf, and a column layout as text.

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "qi/snapshot/column_choice.h"

namespace qi::services::detail {

template <typename Value>
using Named = std::pair<std::wstring_view, Value>;

// The value of `name` in `names`; nullopt for a name it lacks.
template <typename Value, std::size_t N>
[[nodiscard]] std::optional<Value> ValueNamed(const std::array<Named<Value>, N>& names,
                                              std::wstring_view name) {
  const auto found = std::ranges::find(names, name, &Named<Value>::first);
  return found == names.end() ? std::nullopt : std::optional(found->second);
}

// The name of `value`, which `names` holds.
template <typename Value, std::size_t N>
[[nodiscard]] std::wstring_view NameOf(const std::array<Named<Value>, N>& names, Value value) {
  return std::ranges::find(names, value, &Named<Value>::second)->first;
}

// All of `text` as a number in `base`; nullopt for anything else in it.
[[nodiscard]] inline std::optional<std::uint32_t> NumberOf(std::wstring_view text, int base) {
  std::string digits;
  for (const wchar_t c : text) {
    if (c > L'z') {
      return std::nullopt;
    }
    digits.push_back(static_cast<char>(c));
  }
  std::uint32_t number = 0;
  const char* const end = std::to_address(digits.end());
  const auto [stopped, error] = std::from_chars(std::to_address(digits.begin()), end, number, base);
  return error == std::errc() && stopped == end ? std::optional(number) : std::nullopt;
}

// `text` cut at its first `separator`; the second part is empty without one.
[[nodiscard]] inline std::pair<std::wstring_view, std::wstring_view> Cut(std::wstring_view text,
                                                                         wchar_t separator) {
  const std::size_t at = text.find(separator);
  return at == std::wstring_view::npos ? std::pair(text, std::wstring_view())
                                       : std::pair(text.substr(0, at), text.substr(at + 1));
}

// <column>:<width>, the columns in order, between commas.
template <typename Column, std::size_t N>
[[nodiscard]] std::wstring ColumnsText(std::span<const snapshot::ShownColumnOf<Column>> columns,
                                       const std::array<Named<Column>, N>& names) {
  std::wstring text;
  for (const snapshot::ShownColumnOf<Column>& shown : columns) {
    text.append(text.empty() ? L"" : L",")
        .append(std::format(L"{}:{}", NameOf(names, shown.column), shown.width));
  }
  return text;
}

// The length of ColumnsText for every column of `names` at the widest.
template <typename Column, std::size_t N>
[[nodiscard]] consteval std::size_t LongestColumnsText(const std::array<Named<Column>, N>& names) {
  constexpr int kBase = 10;
  std::size_t length = 0;
  for (const auto& [name, column] : names) {
    length += name.size() + 2;  // ":" and ",".
    for (int width = snapshot::kWidestColumn; width > 0; width /= kBase) {
      ++length;
    }
  }
  return length;
}

// The columns of ColumnsText's form; a column this version does not know is left out.
template <typename Column, std::size_t N>
[[nodiscard]] std::vector<snapshot::ShownColumnOf<Column>> ColumnsOfText(
    std::wstring_view text, const std::array<Named<Column>, N>& names) {
  constexpr int kDecimal = 10;
  std::vector<snapshot::ShownColumnOf<Column>> columns;
  while (!text.empty()) {
    const auto [one, rest] = Cut(text, L',');
    text = rest;
    const auto [name, width] = Cut(one, L':');
    const std::optional<Column> column = ValueNamed(names, name);
    const std::optional<std::uint32_t> pixels = NumberOf(width, kDecimal);
    if (column && pixels) {
      columns.push_back({.column = *column,
                         .width = static_cast<int>(std::min(
                             *pixels, static_cast<std::uint32_t>(snapshot::kWidestColumn)))});
    }
  }
  return columns;
}

}  // namespace qi::services::detail
