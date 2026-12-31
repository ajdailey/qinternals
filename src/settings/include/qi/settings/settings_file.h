#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace qi::settings {

// Bytes read from or written to qinternals.conf at most.
inline constexpr std::size_t kSettingsFileCap = std::size_t{1024} * 1024;
// Keys in it at most: each change of a setting copies them all.
inline constexpr std::size_t kMostSettingsKeys = 1000;

// Key to value, keys in ordinal order; `version` is not among them.
using SettingsValues = std::map<std::wstring, std::wstring, std::less<>>;

enum class SettingsProblem : std::uint8_t {
  kTooLarge,       // Over kSettingsFileCap.
  kNotUtf8,        // An invalid UTF-8 sequence.
  kMalformedLine,  // Not key=value, a key outside [A-Za-z0-9._-], or a CR inside a line.
  kDuplicateKey,
  kTooManyKeys,   // Over kMostSettingsKeys.
  kBadVersion,    // `version` not a number, or 0.
  kNewerVersion,  // `version` above 1: a later QInternals wrote the file.
};

struct SettingsError {
  SettingsProblem problem = SettingsProblem::kMalformedLine;
  std::size_t line = 0;  // 1-based; 0 when the problem is the whole file.
};

// Parses qinternals.conf: UTF-8 after one optional BOM; lines end in LF or CRLF; blank lines and
// lines starting with '#' are skipped; every other line is key=value, the value taken verbatim
// up to the line end. A missing `version` reads as 1, so an empty file is valid.
[[nodiscard]] std::expected<SettingsValues, SettingsError> ParseSettings(
    std::span<const std::byte> bytes);

// `version=1`, then each key=value in key order, LF line ends, no BOM. Fails with kMalformedLine
// for a key or value ParseSettings would not read back, kTooManyKeys past kMostSettingsKeys,
// kTooLarge past kSettingsFileCap.
[[nodiscard]] std::expected<std::vector<std::byte>, SettingsError> SerializeSettings(
    const SettingsValues& values);

// Whether `key` is non-empty and every character is in [A-Za-z0-9._-].
[[nodiscard]] bool IsValidKey(std::wstring_view key) noexcept;

}  // namespace qi::settings
