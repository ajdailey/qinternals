#include "qi/settings/settings.h"

#include <cstddef>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace qi::settings {
namespace {

[[nodiscard]] std::wstring IndexedKey(std::wstring_view prefix, std::size_t index) {
  return std::format(L"{}.{}", prefix, index);
}

// Whether `key` is <prefix>.<digits>.
[[nodiscard]] bool IsListKey(std::wstring_view key, std::wstring_view prefix) noexcept {
  if (key.size() <= prefix.size() + 1 || !key.starts_with(prefix) ||
      key.at(prefix.size()) != L'.') {
    return false;
  }
  const std::wstring_view index = key.substr(prefix.size() + 1);
  return index.find_first_not_of(L"0123456789") == std::wstring_view::npos;
}

void Check(std::wstring_view key, std::wstring_view value) {
  if (!IsValidKey(key) || key == L"version" ||
      value.find_first_of(L"\r\n") != std::wstring_view::npos) {
    throw std::invalid_argument("settings key or value qinternals.conf cannot hold");
  }
}

}  // namespace

Settings::Settings() : values_(std::make_shared<const SettingsValues>()) {}

Settings::Settings(SettingsValues values)
    : values_(std::make_shared<const SettingsValues>(std::move(values))) {}

bool Settings::log_file() const { return Value(kLogFileKey) == L"true"; }

Settings Settings::WithLogFile(bool attach) const {
  return WithValue(kLogFileKey, attach ? L"true" : L"false");
}

ThemeSetting Settings::theme() const {
  const std::optional<std::wstring> value = Value(kThemeKey);
  if (value == L"light") {
    return ThemeSetting::kLight;
  }
  if (value == L"dark") {
    return ThemeSetting::kDark;
  }
  return ThemeSetting::kSystem;
}

Settings Settings::WithTheme(ThemeSetting theme) const {
  switch (theme) {
    case ThemeSetting::kLight:
      return WithValue(kThemeKey, L"light");
    case ThemeSetting::kDark:
      return WithValue(kThemeKey, L"dark");
    case ThemeSetting::kSystem:
      break;
  }
  return WithValue(kThemeKey, L"system");
}

std::optional<std::wstring> Settings::Value(std::wstring_view key) const {
  const auto found = values_->find(key);
  if (found == values_->end()) {
    return std::nullopt;
  }
  return found->second;
}

Settings Settings::WithValue(std::wstring_view key, std::wstring_view value) const {
  Check(key, value);
  SettingsValues values = *values_;
  values.insert_or_assign(std::wstring(key), std::wstring(value));
  return Settings(std::move(values));
}

Settings Settings::WithoutValue(std::wstring_view key) const {
  SettingsValues values = *values_;
  if (const auto found = values.find(key); found != values.end()) {
    values.erase(found);
  }
  return Settings(std::move(values));
}

std::vector<std::wstring> Settings::List(std::wstring_view prefix) const {
  std::vector<std::wstring> list;
  for (std::size_t i = 0;; ++i) {
    const auto found = values_->find(IndexedKey(prefix, i));
    if (found == values_->end()) {
      return list;
    }
    list.push_back(found->second);
  }
}

Settings Settings::WithList(std::wstring_view prefix, std::span<const std::wstring> values) const {
  SettingsValues result;
  for (const auto& [key, value] : *values_) {
    if (!IsListKey(key, prefix)) {
      result.emplace(key, value);
    }
  }
  std::size_t index = 0;
  for (const std::wstring& value : values) {
    std::wstring key = IndexedKey(prefix, index++);
    Check(key, value);
    result.emplace(std::move(key), value);
  }
  return Settings(std::move(result));
}

}  // namespace qi::settings
