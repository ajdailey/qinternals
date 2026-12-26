#include "qi/settings/settings_file.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

#include "qi/common/expected.h"
#include "qi/native/text.h"

namespace qi::settings {
namespace {

constexpr std::wstring_view kVersionKey = L"version";
constexpr std::wstring_view kVersion = L"1";
constexpr std::array<std::byte, 3> kBom = {std::byte{0xEF}, std::byte{0xBB}, std::byte{0xBF}};

[[nodiscard]] bool IsValidValue(std::wstring_view value) noexcept {
  return value.find_first_of(L"\r\n") == std::wstring_view::npos;
}

}  // namespace

bool IsValidKey(std::wstring_view key) noexcept {
  return !key.empty() && std::ranges::all_of(key, [](wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') ||
           c == L'.' || c == L'_' || c == L'-';
  });
}

std::expected<SettingsValues, SettingsError> ParseSettings(std::span<const std::byte> bytes) {
  if (bytes.size() > kSettingsFileCap) {
    return std::unexpected(SettingsError{.problem = SettingsProblem::kTooLarge});
  }
  if (bytes.size() >= kBom.size() && std::ranges::equal(bytes.first(kBom.size()), kBom)) {
    bytes = bytes.subspan(kBom.size());
  }
  const Result<std::wstring> text = native::Utf8ToUtf16(bytes);
  if (!text) {
    return std::unexpected(SettingsError{.problem = SettingsProblem::kNotUtf8});
  }
  SettingsValues values;
  bool versioned = false;
  std::size_t number = 0;
  std::wstring_view rest = *text;
  while (!rest.empty()) {
    ++number;
    const std::size_t end = rest.find(L'\n');
    std::wstring_view line = rest.substr(0, end);
    rest = end == std::wstring_view::npos ? std::wstring_view() : rest.substr(end + 1);
    if (line.ends_with(L'\r')) {
      line.remove_suffix(1);
    }
    if (line.empty() || line.front() == L'#') {
      continue;
    }
    const std::size_t equals = line.find(L'=');
    const SettingsError malformed{.problem = SettingsProblem::kMalformedLine, .line = number};
    if (equals == std::wstring_view::npos) {
      return std::unexpected(malformed);
    }
    const std::wstring_view key = line.substr(0, equals);
    const std::wstring_view value = line.substr(equals + 1);
    if (!IsValidKey(key) || !IsValidValue(value)) {
      return std::unexpected(malformed);
    }
    if (key == kVersionKey) {
      if (versioned) {
        return std::unexpected(
            SettingsError{.problem = SettingsProblem::kDuplicateKey, .line = number});
      }
      if (value != kVersion) {
        const std::wstring_view digits =
            value.substr(std::min(value.find_first_not_of(L'0'), value.size()));
        const bool newer = value.find_first_not_of(L"0123456789") == std::wstring_view::npos &&
                           !digits.empty() && digits != kVersion;
        return std::unexpected(SettingsError{
            .problem = newer ? SettingsProblem::kNewerVersion : SettingsProblem::kBadVersion,
            .line = number});
      }
      versioned = true;
      continue;
    }
    if (values.size() == kMostSettingsKeys && !values.contains(key)) {
      return std::unexpected(
          SettingsError{.problem = SettingsProblem::kTooManyKeys, .line = number});
    }
    if (!values.emplace(std::wstring(key), std::wstring(value)).second) {
      return std::unexpected(
          SettingsError{.problem = SettingsProblem::kDuplicateKey, .line = number});
    }
  }
  return values;
}

std::expected<std::vector<std::byte>, SettingsError> SerializeSettings(
    const SettingsValues& values) {
  if (values.size() > kMostSettingsKeys) {
    return std::unexpected(SettingsError{.problem = SettingsProblem::kTooManyKeys});
  }
  std::wstring text = std::wstring(kVersionKey) + L"=" + std::wstring(kVersion) + L"\n";
  for (const auto& [key, value] : values) {
    if (!IsValidKey(key) || key == kVersionKey || !IsValidValue(value)) {
      return std::unexpected(SettingsError{.problem = SettingsProblem::kMalformedLine});
    }
    text.append(key).append(L"=").append(value).append(L"\n");
  }
  const Result<std::string> bytes = native::Utf16ToUtf8(text);
  if (!bytes) {
    return std::unexpected(SettingsError{.problem = SettingsProblem::kNotUtf8});
  }
  if (bytes->size() > kSettingsFileCap) {
    return std::unexpected(SettingsError{.problem = SettingsProblem::kTooLarge});
  }
  const auto view = std::as_bytes(std::span(*bytes));
  return std::vector<std::byte>(view.begin(), view.end());
}

}  // namespace qi::settings
