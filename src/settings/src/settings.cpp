#include "qi/settings/settings.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace qi::settings {
namespace {

constexpr std::array kSymbolKeys{kSymbolServerKey, kSymbolCacheKey};
constexpr std::array kOtherKeys{kLogFileKey,
                                kThemeKey,
                                kSignaturesVerifyKey,
                                kSignaturesOnlineKey,
                                kProcessesOrderKey,
                                kProcessesPseudoRowsKey,
                                kProcessesColumnsKey,
                                kProcessesHeatmapKey,
                                kProcessesIntervalKey,
                                kProcessesLowerPaneKey,
                                kProcessesLowerViewKey,
                                kNetworkResolveKey,
                                kNetworkColumnsKey,
                                kNetworkOrderKey};

// The keys that are read, each at its longest, are a file SerializeSettings writes.
constexpr std::size_t kMostKeyBytes = 64;  // Also "=" and the line's end.
constexpr std::size_t kMostUtf8Bytes = 3;  // Of one UTF-16 character.
constexpr std::size_t kViewKeys =
    kOtherKeys.size() + kMostColumnSetKeys + (kHighlightNames.size() * 3);
static_assert(kSymbolKeys.size() + kViewKeys <= kMostSettingsKeys);
static_assert((kSymbolKeys.size() * (kMostKeyBytes + (kLongestSymbolValue * kMostUtf8Bytes))) +
                  ((kViewKeys + 1) * (kMostKeyBytes + (kLongestViewValue * kMostUtf8Bytes))) <=
              kSettingsFileCap);

// What follows "<prefix>." in `key`; empty for another key.
[[nodiscard]] std::wstring_view Below(std::wstring_view key, std::wstring_view prefix) noexcept {
  return key.size() > prefix.size() && key.starts_with(prefix) && key.at(prefix.size()) == L'.'
             ? key.substr(prefix.size() + 1)
             : std::wstring_view();
}

[[nodiscard]] bool IsColumnSet(std::wstring_view key) {
  const std::wstring_view index = Below(key, kProcessesColumnSetsKey);
  for (std::size_t i = 0; i < kMostColumnSetKeys; ++i) {
    if (index == std::to_wstring(i)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] bool IsHighlight(std::wstring_view key) noexcept {
  const std::wstring_view choice = Below(key, kProcessesHighlightKey);
  return std::ranges::any_of(kHighlightNames, [choice](std::wstring_view name) {
    const std::wstring_view theme = Below(choice, name);
    return choice == name || theme == kLightColor || theme == kDarkColor;
  });
}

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

std::optional<std::size_t> LongestValueOf(std::wstring_view key) {
  if (std::ranges::contains(kSymbolKeys, key)) {
    return kLongestSymbolValue;
  }
  return std::ranges::contains(kOtherKeys, key) || IsColumnSet(key) || IsHighlight(key)
             ? std::optional(kLongestViewValue)
             : std::nullopt;
}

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
