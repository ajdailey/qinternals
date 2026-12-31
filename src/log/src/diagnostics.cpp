#include "qi/log/diagnostics.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/log/log.h"
#include "qi/log/zip.h"
#include "qi/native/files.h"
#include "qi/native/system_info.h"
#include "qi/native/text.h"

namespace qi::log {
namespace {

constexpr std::uint64_t kSettingsBytes = 1024ULL * 1024;
constexpr std::uint32_t kFileNotFound = 2;  // ERROR_FILE_NOT_FOUND
constexpr std::uint32_t kPathNotFound = 3;  // ERROR_PATH_NOT_FOUND

[[nodiscard]] std::vector<std::byte> Utf8(const std::wstring& text) {
  const Result<std::string> bytes = native::Utf16ToUtf8(text, native::InvalidText::kReplace);
  if (!bytes) {
    return {};
  }
  const auto view = std::as_bytes(std::span(*bytes));
  return {view.begin(), view.end()};
}

[[nodiscard]] std::string LowerAscii(std::string_view text) {
  std::string lower(text);
  std::ranges::transform(lower, lower.begin(), [](char c) {
    constexpr char kLower = 'a' - 'A';
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + kLower) : c;
  });
  return lower;
}

// What the bundle says in place of `line`, which has no line end: nullopt for the line itself,
// empty when it is left out.
[[nodiscard]] std::optional<std::string> InPlaceOf(std::string_view line,
                                                   const std::vector<std::string>& keys) {
  const std::string lower = LowerAscii(line);
  for (const std::string& key : keys) {
    const std::size_t found = lower.find(key);
    if (found != std::string::npos) {
      const std::string_view after = line.substr(found + key.size());
      return after.find_first_not_of("= \t") == std::string_view::npos ? std::string()
                                                                       : key + "=<set>";
    }
  }
  // An address under a key that is no key of QInternals, a mistyped one for example.
  return lower.contains("://") ? std::optional<std::string>("<withheld>") : std::nullopt;
}

// `settings` without the values of `keys`, which are ASCII in lower case. A file edited by hand can
// hold a key in other letter case, with spaces or in a comment: a line that has a key anywhere
// reads <key>=<set>, or is left out when nothing follows the key. A line with another address reads
// <withheld>, and so does a file that is no UTF-8 text.
[[nodiscard]] std::vector<std::byte> Withheld(std::span<const std::byte> settings,
                                              const std::vector<std::wstring>& keys) {
  std::vector<std::string> withheld;
  for (const std::wstring& key : keys) {
    std::string narrow;
    for (const wchar_t c : key) {
      narrow.push_back(static_cast<char>(c));
    }
    withheld.push_back(LowerAscii(narrow));
  }
  std::string bytes(settings.size(), '\0');
  std::memcpy(bytes.data(), settings.data(), settings.size());
  const std::string_view text(bytes);
  std::string out;
  std::size_t start = 0;
  // A leading BOM, which the settings reader skips, is copied.
  constexpr std::string_view kBom = "\xEF\xBB\xBF";
  if (text.starts_with(kBom)) {
    out.append(kBom);
    start = kBom.size();
  }
  if (text.contains('\0')) {  // UTF-16, where no key would be found.
    out.append("<withheld>");
    start = text.size();
  }
  while (start < text.size()) {
    const std::size_t end = text.find('\n', start);
    const std::size_t next = end == std::string_view::npos ? text.size() : end + 1;
    const std::string_view line = text.substr(start, next - start);
    std::string_view content = line;
    while (content.ends_with('\n') || content.ends_with('\r')) {
      content.remove_suffix(1);
    }
    const std::optional<std::string> instead = InPlaceOf(content, withheld);
    if (!instead) {
      out.append(line);
    } else if (!instead->empty()) {
      out.append(*instead).append(line.substr(content.size()));
    }
    start = next;
  }
  const auto view = std::as_bytes(std::span(out));
  return {view.begin(), view.end()};
}

[[nodiscard]] std::vector<std::byte> ErrorText(const Error& error) {
  return Utf8(std::format(L"not read: {}\r\n", error.ToString()));
}

}  // namespace

Result<std::wstring> WriteDiagnostics(const native::HeldDirectory& settings_folder,
                                      const DiagnosticsInput& input,
                                      const CaptureStatistics& statistics) {
  std::vector<ZipEntry> entries;
  if (input.log_file_name) {
    // Held for the read: the writer can detach and release its own hold at any time.
    const Result<native::HeldDirectory> logs =
        native::HeldDirectory::OpenIn(settings_folder, kLogsFolderName, native::IfMissing::kFail);
    Result<std::vector<std::byte>> log =
        logs ? native::ReadFileTail(*logs, *input.log_file_name, kBundleLogBytes)
             : Result<std::vector<std::byte>>(std::unexpected(logs.error()));
    entries.push_back({.name = "log.txt", .data = log ? *std::move(log) : ErrorText(log.error())});
  } else {
    std::wstring text;
    for (const std::wstring& line : input.recent_lines) {
      text.append(line).append(L"\r\n");
    }
    entries.push_back({.name = "log.txt", .data = Utf8(text)});
  }
  if (input.settings_file_name) {
    Result<std::vector<std::byte>> settings =
        native::ReadFileCapped(settings_folder, *input.settings_file_name, kSettingsBytes);
    if (settings) {
      entries.push_back(
          {.name = "qinternals.conf", .data = Withheld(*settings, input.withheld_keys)});
    } else if (const std::uint32_t code = settings.error().code();
               code != kFileNotFound && code != kPathNotFound) {
      entries.push_back({.name = "qinternals.conf", .data = ErrorText(settings.error())});
    }
  }
  entries.push_back({.name = "windows.txt", .data = Utf8(input.windows)});
  entries.push_back({.name = "probes.txt", .data = Utf8(input.probe_report)});
  entries.push_back({.name = "capture-statistics.txt", .data = Utf8(statistics.Text())});

  const native::LocalTime now = native::LocalTimeNow();
  Result<std::vector<std::byte>> zip = BuildStoredZip(entries, now);
  if (!zip) {
    return std::unexpected(zip.error());
  }
  const std::wstring name =
      std::format(L"qinternals-diagnostics-{:04}{:02}{:02}-{:02}{:02}{:02}-{}.zip", now.year,
                  now.month, now.day, now.hour, now.minute, now.second, native::CurrentProcessId());
  if (const Result<void> written = native::WriteFileReplacing(settings_folder, name, *zip);
      !written) {
    return std::unexpected(written.error());
  }
  return settings_folder.Child(name);
}

}  // namespace qi::log
