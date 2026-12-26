#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/native/folders.h"

namespace qi::settings {

// A file in the executable's folder that selects portable mode; so does qinternals.conf there.
inline constexpr std::wstring_view kPortableMarker = L"portable.txt";
inline constexpr std::wstring_view kSettingsFileName = L"qinternals.conf";

// Whether Hold creates a missing folder.
enum class Create : std::uint8_t { kIfMissing, kNo };

// Where qinternals.conf, the logs folder and the diagnostics zip live. Chosen once at startup
// (ChooseLocation) and passed to what reads or writes there. Every read or write there goes
// through a Hold, kept for as long as names under the folder are used.
class SettingsLocation {
 public:
  SettingsLocation(const SettingsLocation&) = delete;
  SettingsLocation& operator=(const SettingsLocation&) = delete;
  SettingsLocation(SettingsLocation&&) = delete;
  SettingsLocation& operator=(SettingsLocation&&) = delete;
  virtual ~SettingsLocation() = default;

  // The folder, without a trailing separator.
  [[nodiscard]] virtual const std::wstring& folder() const noexcept = 0;
  // For About and the diagnostics: whether this is the executable's folder.
  [[nodiscard]] virtual bool portable() const noexcept = 0;
  // The folder held (native::HeldDirectory): while the result lives, the folder and its ancestors
  // refuse rename and delete. A missing folder fails with ERROR_FILE_NOT_FOUND unless `create`
  // makes it. Blocks: call it from a worker.
  [[nodiscard]] virtual Result<native::HeldDirectory> Hold(Create create) const = 0;
  // Another one for the same folder. Does no file work.
  [[nodiscard]] virtual std::unique_ptr<SettingsLocation> Clone() const = 0;

 protected:
  SettingsLocation() = default;
};

// QInternals in the user's local application data folder (native::LocalAppDataFolder, normally
// %LOCALAPPDATA%): created, with the security its parent gives it, at the first write.
// Hold refuses a junction or symbolic link at it or on the way to it
// (ERROR_REPARSE_POINT_ENCOUNTERED): the handle's final path must name the folder. It refuses
// (ERROR_BAD_PATHNAME) a settings folder that is the executable's folder or inside it, comparing
// final paths with the executable's folder followed through any junction: a local application data
// folder at or under that folder before anything is created, and a held settings folder that lands
// there (a data folder that is its parent). Installed mode never writes into the executable's
// folder, where a qinternals.conf is the portable marker for every user of that copy.
class InstalledLocation final : public SettingsLocation {
 public:
  // `local_app_data` is the user's local application data folder.
  InstalledLocation(std::wstring_view local_app_data, std::wstring executable_folder);

  [[nodiscard]] const std::wstring& folder() const noexcept override { return folder_; }
  [[nodiscard]] bool portable() const noexcept override { return false; }
  [[nodiscard]] Result<native::HeldDirectory> Hold(Create create) const override;
  [[nodiscard]] std::unique_ptr<SettingsLocation> Clone() const override;

 private:
  std::wstring local_app_data_;
  std::wstring executable_folder_;
  std::wstring folder_;
};

// The executable's folder, which exists: nothing is written outside it. Hold follows any junction
// or symbolic link, the folder itself included, and takes the folder where the handle lands:
// whoever controls the executable's folder controls the executable.
class PortableLocation final : public SettingsLocation {
 public:
  explicit PortableLocation(std::wstring executable_folder) noexcept;

  [[nodiscard]] const std::wstring& folder() const noexcept override { return folder_; }
  [[nodiscard]] bool portable() const noexcept override { return true; }
  [[nodiscard]] Result<native::HeldDirectory> Hold(Create create) const override;
  [[nodiscard]] std::unique_ptr<SettingsLocation> Clone() const override;

 private:
  std::wstring folder_;
};

// PortableLocation when `executable_folder` holds portable.txt or qinternals.conf, else
// InstalledLocation under `local_app_data`. Fails with the error of `local_app_data`,
// which portable mode does not use, ERROR_PATH_NOT_FOUND for an empty one, or the error of the
// marker check.
[[nodiscard]] Result<std::unique_ptr<SettingsLocation>> ChooseLocation(
    const std::wstring& executable_folder, const Result<std::wstring>& local_app_data);

// ChooseLocation for this process: its executable's folder and native::LocalAppDataFolder.
[[nodiscard]] Result<std::unique_ptr<SettingsLocation>> SelectLocation();

}  // namespace qi::settings
