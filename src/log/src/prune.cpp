#include "prune.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <string_view>

#include "qi/log/log.h"
#include "qi/native/files.h"
#include "qi/native/system_info.h"

namespace qi::log::detail {
namespace {

constexpr std::wstring_view kLogSuffix = L".log";
constexpr std::wstring_view kRolledSuffix = L".log.1";

// The process id in a file name of the form <program>-<pid>.log or <program>-<pid>.log.1.
[[nodiscard]] std::optional<std::uint32_t> OtherProcessFile(std::wstring_view name) {
  if (name.ends_with(kRolledSuffix)) {
    name.remove_suffix(kRolledSuffix.size());
  } else if (name.ends_with(kLogSuffix)) {
    name.remove_suffix(kLogSuffix.size());
  } else {
    return std::nullopt;
  }
  const std::size_t dash = name.rfind(L'-');
  if (dash == std::wstring_view::npos || dash == 0 || dash + 1 == name.size()) {
    return std::nullopt;
  }
  const std::wstring_view digits = name.substr(dash + 1);
  constexpr std::size_t kMaxDigits = 10;
  if (digits.size() > kMaxDigits ||
      !std::ranges::all_of(digits, [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
    return std::nullopt;
  }
  std::uint64_t id = 0;
  constexpr std::uint64_t kBase = 10;
  for (const wchar_t c : digits) {
    id = id * kBase + static_cast<std::uint64_t>(c - L'0');
  }
  if (id > std::numeric_limits<std::uint32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(id);
}

}  // namespace

std::vector<std::wstring> PruneEndedProcessFiles(const native::HeldDirectory& logs) {
  std::vector<std::wstring> lines;
  const Result<std::vector<native::DirectoryEntry>> entries = native::ListDirectory(logs.path());
  if (!entries) {
    lines.push_back(entries.error().ToString());
    return lines;
  }
  const std::uint32_t self = native::CurrentProcessId();
  const auto now = std::chrono::file_clock::now();
  for (const native::DirectoryEntry& entry : *entries) {
    const std::optional<std::uint32_t> owner = OtherProcessFile(entry.name);
    if (entry.directory || !owner || *owner == self ||
        now - entry.last_write < std::chrono::days(kPruneAgeDays) ||
        native::ProcessIsRunning(*owner)) {
      continue;
    }
    const std::wstring path = logs.Child(entry.name);
    const Result<void> deleted = native::RemoveFile(logs, entry.name);
    lines.push_back(deleted ? std::format(L"deleted {}", path) : deleted.error().ToString());
  }
  return lines;
}

}  // namespace qi::log::detail
