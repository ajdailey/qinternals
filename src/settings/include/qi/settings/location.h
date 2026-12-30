#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/folders.h"
#include "qi/settings/run_user.h"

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
// Any program of the user can change which folder is the local application data folder. A run as
// administrator, or one whose rights cannot be read, therefore uses it only when it is in the
// user's profile folder or belongs to the user; each Hold looks at the folder it holds, before
// anything is created, and refuses another one (ERROR_INVALID_OWNER).
class InstalledLocation final : public SettingsLocation {
 public:
  // `local_app_data` is the local application data folder of `user`, which is not null.
  InstalledLocation(std::wstring_view local_app_data, std::wstring executable_folder,
                    std::shared_ptr<const RunUser> user);

  [[nodiscard]] const std::wstring& folder() const noexcept override { return folder_; }
  [[nodiscard]] bool portable() const noexcept override { return false; }
  [[nodiscard]] Result<native::HeldDirectory> Hold(Create create) const override;
  [[nodiscard]] std::unique_ptr<SettingsLocation> Clone() const override;
  // Whether this run may use the local application data folder: Hold's error when it may not.
  // Opens nothing when the run has no administrator rights. Blocks: call it from a worker.
  [[nodiscard]] Result<void> CheckUsable() const;

 private:
  [[nodiscard]] Result<native::HeldDirectory> HoldLocalAppData() const;

  std::wstring local_app_data_;
  std::wstring executable_folder_;
  std::shared_ptr<const RunUser> user_;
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

// Why a run has no settings folder.
struct NoLocation {
  Error error;
  // The local application data folder, when a run as administrator may not use it; else empty.
  std::wstring unusable_folder{};
};

using LocationChoice = std::expected<std::unique_ptr<SettingsLocation>, NoLocation>;

// PortableLocation when `executable_folder` holds portable.txt or qinternals.conf, else
// InstalledLocation of `user` under `local_app_data`. Fails with the error of `local_app_data`,
// which portable mode does not use, ERROR_PATH_NOT_FOUND for an empty one, the error of the marker
// check or that of InstalledLocation::CheckUsable.
[[nodiscard]] LocationChoice ChooseLocation(const std::wstring& executable_folder,
                                            const Result<std::wstring>& local_app_data,
                                            std::shared_ptr<const RunUser> user);

// ChooseLocation for this process: its executable's folder, native::LocalAppDataFolder and
// ProcessRunUser.
[[nodiscard]] LocationChoice SelectLocation();

}  // namespace qi::settings
