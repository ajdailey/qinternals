#include "qi/log/diagnostics.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <expected>
#include <format>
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

// `settings` with each line of a withheld key replaced by <key>=<set>, or left out when its value
// is empty. Keys are ASCII ([A-Za-z0-9._-]), so a line is compared byte for byte.
[[nodiscard]] std::vector<std::byte> Withheld(std::span<const std::byte> settings,
                                              const std::vector<std::wstring>& keys) {
  std::vector<std::string> withheld;
  for (const std::wstring& key : keys) {
    std::string narrow;
    for (const wchar_t c : key) {
      narrow.push_back(static_cast<char>(c));
    }
    withheld.push_back(std::move(narrow));
  }
  std::string bytes(settings.size(), '\0');
  std::memcpy(bytes.data(), settings.data(), settings.size());
  const std::string_view text(bytes);
  std::string out;
  std::size_t start = 0;
  // A leading BOM, which the settings reader skips, is copied and not taken as part of a key.
  constexpr std::string_view kBom = "\xEF\xBB\xBF";
  if (text.starts_with(kBom)) {
    out.append(kBom);
    start = kBom.size();
  }
  while (start < text.size()) {
    const std::size_t end = text.find('\n', start);
    const std::size_t next = end == std::string_view::npos ? text.size() : end + 1;
    const std::string_view line = text.substr(start, next - start);
    std::string_view content = line;
    while (content.ends_with('\n') || content.ends_with('\r')) {
      content.remove_suffix(1);
    }
    const std::size_t equals = content.find('=');
    const bool hidden = equals != std::string_view::npos &&
                        std::ranges::find(withheld, content.substr(0, equals)) != withheld.end();
    if (!hidden) {
      out.append(line);
    } else if (equals + 1 < content.size()) {
      out.append(content.substr(0, equals + 1)).append("<set>").append(line.substr(content.size()));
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
      std::format(L"qinternals-diagnostics-{:04}{:02}{:02}-{:02}{:02}{:02}.zip", now.year,
                  now.month, now.day, now.hour, now.minute, now.second);
  if (const Result<void> written = native::WriteFileReplacing(settings_folder, name, *zip);
      !written) {
    return std::unexpected(written.error());
  }
  return settings_folder.Child(name);
}

}  // namespace qi::log
