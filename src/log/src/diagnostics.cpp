#include "qi/log/diagnostics.h"

#include <cstddef>
#include <expected>
#include <format>
#include <span>
#include <utility>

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
        native::HeldDirectory::Open(settings_folder.Child(kLogsFolderName));
    Result<std::vector<std::byte>> log =
        logs ? native::ReadFileTail(logs->Child(*input.log_file_name), kBundleLogBytes)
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
        native::ReadFileCapped(settings_folder.Child(*input.settings_file_name), kSettingsBytes);
    if (settings) {
      entries.push_back({.name = "qinternals.conf", .data = *std::move(settings)});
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
  std::wstring path = settings_folder.Child(
      std::format(L"qinternals-diagnostics-{:04}{:02}{:02}-{:02}{:02}{:02}.zip", now.year,
                  now.month, now.day, now.hour, now.minute, now.second));
  if (const Result<void> written = native::WriteFileReplacing(path, *zip); !written) {
    return std::unexpected(written.error());
  }
  return path;
}

}  // namespace qi::log
