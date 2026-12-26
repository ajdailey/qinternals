#include "qi/settings/store.h"

#include <chrono>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "make_room.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"

namespace qi::settings {
namespace {

constexpr std::wstring_view kComponent = L"settings";
constexpr std::uint32_t kFileNotFound = 2;    // ERROR_FILE_NOT_FOUND
constexpr std::uint32_t kPathNotFound = 3;    // ERROR_PATH_NOT_FOUND
constexpr std::uint32_t kAccessDenied = 5;    // ERROR_ACCESS_DENIED
constexpr std::uint32_t kWriteProtect = 19;   // ERROR_WRITE_PROTECT
constexpr std::uint32_t kSharing = 32;        // ERROR_SHARING_VIOLATION
constexpr std::uint32_t kLocked = 33;         // ERROR_LOCK_VIOLATION
constexpr std::uint32_t kFileTooLarge = 223;  // ERROR_FILE_TOO_LARGE
constexpr std::uint32_t kInvalidData = 13;    // ERROR_INVALID_DATA
// The largest file the quarantine copies; a larger one disables saving instead.
constexpr std::uint64_t kQuarantineCap = 64ULL * 1024 * 1024;
// How long Load tries to read a file in use, and the pause between two tries.
constexpr std::chrono::milliseconds kReadBound{250};
constexpr std::chrono::milliseconds kReadPause{25};

// Whether a read failed because another program has the file open or a part of it locked.
[[nodiscard]] bool IsInUse(std::uint32_t code) noexcept {
  return code == kSharing || code == kLocked;
}

[[nodiscard]] std::wstring_view ProblemText(SettingsProblem problem) noexcept {
  switch (problem) {
    case SettingsProblem::kTooLarge:
      return L"larger than 1 MiB";
    case SettingsProblem::kNotUtf8:
      return L"not UTF-8";
    case SettingsProblem::kMalformedLine:
      return L"not key=value";
    case SettingsProblem::kDuplicateKey:
      return L"duplicate key";
    case SettingsProblem::kTooManyKeys:
      return L"more than 1,000 keys";
    case SettingsProblem::kBadVersion:
      return L"version is not 1";
    case SettingsProblem::kNewerVersion:
      return L"written by a later version";
  }
  return L"malformed";
}

}  // namespace

void Pause(std::chrono::milliseconds time) { std::this_thread::sleep_for(time); }

SettingsStore::SettingsStore(const SettingsLocation& location, LogSink& log, StoreParts parts)
    : location_(&location), log_(&log), parts_(std::move(parts)) {}

void SettingsStore::Log(LogLevel level, const std::wstring& message) const noexcept {
  if (log_->Enabled(level)) {
    log_->Write(level, kComponent, message);
  }
}

void SettingsStore::Disable(const Error& error, const std::wstring& message) {
  disabled_ = error;
  Log(LogLevel::kWarn, message);
}

Result<void> SettingsStore::NotSaved(const Error& error) {
  Log(failing_ ? LogLevel::kDebug : LogLevel::kWarn,
      std::format(L"settings not saved, a later save tries again: {}", error.ToString()));
  failing_ = true;
  return std::unexpected(error);
}

Result<std::vector<std::byte>> SettingsStore::ReadSettingsFile(
    const native::HeldDirectory& folder) const {
  const std::chrono::steady_clock::time_point until = parts_.now() + kReadBound;
  for (;;) {
    Result<std::vector<std::byte>> bytes =
        native::ReadFileCapped(folder, kSettingsFileName, kSettingsFileCap);
    if (bytes || !IsInUse(bytes.error().code())) {
      return bytes;
    }
    // The bound is on the time: a read of a file with an opportunistic lock waits by itself.
    if (parts_.now() >= until) {
      return std::unexpected(
          Error::Win32(bytes.error().code(),
                       bytes.error().operation() + L": another program has the file open"));
    }
    parts_.pause(kReadPause);
  }
}

Settings SettingsStore::Load() {
  const Result<native::HeldDirectory> folder = location_->Hold(Create::kNo);
  if (!folder) {
    const std::uint32_t code = folder.error().code();
    if (code == kFileNotFound || code == kPathNotFound) {
      Log(LogLevel::kDebug, std::format(L"{} not found: defaults", location_->folder()));
      return {};
    }
    Disable(folder.error(), std::format(L"settings folder refused, defaults apply, saving "
                                        L"disabled: {}",
                                        folder.error().ToString()));
    return {};
  }
  const std::wstring path = folder->Child(kSettingsFileName);
  const Result<std::vector<std::byte>> bytes = ReadSettingsFile(*folder);
  if (!bytes) {
    const std::uint32_t code = bytes.error().code();
    if (code == kFileNotFound || code == kPathNotFound) {
      Log(LogLevel::kDebug, std::format(L"{} not found: defaults", path));
      return {};
    }
    if (code == kFileTooLarge) {
      quarantine_ = true;
      Log(LogLevel::kWarn, std::format(L"{} not used, defaults apply: larger than 1 MiB", path));
      return {};
    }
    // The file can be fine and only held: keep it, and save nothing over it this run.
    Disable(bytes.error(), std::format(L"{} not read, defaults apply, saving disabled: {}", path,
                                       bytes.error().ToString()));
    return {};
  }
  std::expected<SettingsValues, SettingsError> values = ParseSettings(*bytes);
  if (!values) {
    const SettingsError& error = values.error();
    if (error.problem == SettingsProblem::kNewerVersion) {
      Disable(Error::Win32(kInvalidData, std::format(L"{}: {}", path, ProblemText(error.problem))),
              std::format(L"{} written by a later version: defaults apply, saving disabled", path));
      return {};
    }
    quarantine_ = true;
    Log(LogLevel::kWarn, std::format(L"{} not used, defaults apply: line {}: {}", path, error.line,
                                     ProblemText(error.problem)));
    return {};
  }
  Log(LogLevel::kDebug, std::format(L"{} loaded: {} keys", path, values->size()));
  return Settings(*std::move(values));
}

std::move_only_function<Result<void>(LogSink& log)> SettingsStore::DetachedSave(
    Settings settings) const {
  return [location = std::shared_ptr<const SettingsLocation>(location_->Clone()), store = *this,
          saved = std::move(settings)](LogSink& log) mutable {
    store.location_ = location.get();
    store.log_ = &log;
    return store.Save(saved);
  };
}

Result<void> SettingsStore::Save(const Settings& settings) {
  if (disabled_) {
    return std::unexpected(*disabled_);
  }
  std::expected<std::vector<std::byte>, SettingsError> bytes = SerializeSettings(settings.values());
  if (!bytes && (bytes.error().problem == SettingsProblem::kTooManyKeys ||
                 bytes.error().problem == SettingsProblem::kTooLarge)) {
    const SettingsValues kept = detail::MakeRoom(settings.values());
    bytes = SerializeSettings(kept);
    if (bytes) {
      Log(left_out_ ? LogLevel::kDebug : LogLevel::kWarn,
          std::format(L"settings over 1,000 keys or 1 MiB: saved without {} keys, those not of "
                      L"QInternals first",
                      settings.values().size() - kept.size()));
      left_out_ = true;
    }
  }
  if (!bytes) {
    return NotSaved(Error::Win32(
        bytes.error().problem == SettingsProblem::kTooLarge ? kFileTooLarge : kInvalidData,
        std::format(L"save {}: {}", kSettingsFileName, ProblemText(bytes.error().problem))));
  }
  // Held through the copy and the replace, which work on names in it.
  const Result<native::HeldDirectory> folder = location_->Hold(Create::kIfMissing);
  if (!folder) {
    if (folder.error().code() == kSharing) {
      return NotSaved(folder.error());
    }
    // A refused or unusable folder stays so for the run: one WARN, not one ERROR per save.
    Disable(folder.error(),
            std::format(L"settings saving disabled: {}", folder.error().ToString()));
    return std::unexpected(folder.error());
  }
  const std::wstring path = folder->Child(kSettingsFileName);
  if (quarantine_) {
    const std::wstring invalid = std::wstring(kSettingsFileName) + L".invalid";
    // A capped read and a replace: never written through a link at either name.
    const Result<std::vector<std::byte>> original =
        native::ReadFileCapped(*folder, kSettingsFileName, kQuarantineCap);
    const Result<void> copied = original ? parts_.write(*folder, invalid, *original)
                                         : Result<void>(std::unexpected(original.error()));
    if (!copied) {
      const std::uint32_t code = copied.error().code();
      if (IsInUse(code)) {
        return NotSaved(copied.error());
      }
      if (code != kFileNotFound && code != kPathNotFound) {
        // The original stays; nothing is saved over it this run.
        disabled_ = copied.error();
        Log(LogLevel::kError,
            std::format(L"settings saving disabled, {} kept: {}", path, copied.error().ToString()));
        return std::unexpected(copied.error());
      }
    } else {
      Log(LogLevel::kWarn, std::format(L"{} copied to {}", path, folder->Child(invalid)));
    }
    quarantine_ = false;
  }
  if (const Result<void> written = parts_.write(*folder, kSettingsFileName, *bytes); !written) {
    const std::uint32_t code = written.error().code();
    if (code == kAccessDenied || code == kWriteProtect) {
      Disable(written.error(),
              std::format(L"settings saving disabled: {}", written.error().ToString()));
      return std::unexpected(written.error());
    }
    return NotSaved(written.error());
  }
  if (failing_) {
    failing_ = false;
    Log(LogLevel::kInfo, L"settings saved again");
  }
  return {};
}

}  // namespace qi::settings
