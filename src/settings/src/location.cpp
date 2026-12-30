#include "qi/settings/location.h"

#include <expected>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/native/known_folder.h"
#include "qi/native/system_info.h"
#include "qi/settings/run_user.h"

namespace qi::settings {
namespace {

constexpr std::uint32_t kPathNotFound = 3;     // ERROR_PATH_NOT_FOUND
constexpr std::uint32_t kBadPathname = 161;    // ERROR_BAD_PATHNAME
constexpr std::uint32_t kInvalidOwner = 1307;  // ERROR_INVALID_OWNER
constexpr std::wstring_view kInstalledName = L"QInternals";

// `folder`\`name`; a root that already ends in a separator gets no second one.
[[nodiscard]] std::wstring Join(const std::wstring& folder, std::wstring_view name) {
  std::wstring path = folder;
  if (!path.ends_with(L'\\')) {
    path.push_back(L'\\');
  }
  path.append(name);
  return path;
}

[[nodiscard]] Result<bool> IsFile(const std::wstring& path) {
  const Result<native::PathKind> kind = native::QueryPathKind(path);
  if (!kind) {
    return std::unexpected(kind.error());
  }
  return *kind == native::PathKind::kFile;
}

// Fails unless `folder` is in the profile folder of `user` or belongs to `user`. What cannot be
// read counts as neither.
[[nodiscard]] Result<void> CheckOfUser(const native::HeldDirectory& folder, const RunUser& user) {
  // Followed: the list of profiles names it, and a computer can keep the profiles behind a link.
  const Result<native::HeldDirectory> profile =
      user.ProfileFolder().and_then([](const std::wstring& path) {
        return native::HeldDirectory::Open(path, native::FinalPath::kFollow);
      });
  if (profile && folder.IsAtOrUnder(*profile).value_or(false)) {
    return {};
  }
  const Result<bool> owned = user.Owns(folder);
  if (owned.value_or(false)) {
    return {};
  }
  return std::unexpected(Error::Win32(
      kInvalidOwner,
      std::format(
          L"{}: not used as administrator: not in the user's profile folder{} and not owned "
          L"by the user{}",
          folder.path(),
          profile ? std::wstring() : std::format(L" ({})", profile.error().ToString()),
          owned ? std::wstring() : std::format(L" ({})", owned.error().ToString()))));
}

}  // namespace

InstalledLocation::InstalledLocation(std::wstring_view local_app_data,
                                     std::wstring executable_folder,
                                     std::shared_ptr<const RunUser> user)
    : local_app_data_(local_app_data),
      executable_folder_(std::move(executable_folder)),
      user_(std::move(user)),
      folder_(Join(local_app_data_, kInstalledName)) {}

std::unique_ptr<SettingsLocation> InstalledLocation::Clone() const {
  return std::make_unique<InstalledLocation>(local_app_data_, executable_folder_, user_);
}

Result<native::HeldDirectory> InstalledLocation::HoldLocalAppData() const {
  Result<native::HeldDirectory> held =
      native::HeldDirectory::Open(local_app_data_, native::FinalPath::kMustMatch);
  if (held && user_->Elevated().value_or(true)) {
    if (const Result<void> usable = CheckOfUser(*held, *user_); !usable) {
      return std::unexpected(usable.error());
    }
  }
  return held;
}

Result<void> InstalledLocation::CheckUsable() const {
  if (!user_->Elevated().value_or(true)) {
    return {};
  }
  return HoldLocalAppData().transform([](const native::HeldDirectory& /*held*/) {});
}

Result<native::HeldDirectory> InstalledLocation::Hold(Create create) const {
  // Checked on held handles before anything is created.
  const Result<native::HeldDirectory> parent = HoldLocalAppData();
  if (!parent) {
    return std::unexpected(parent.error());
  }
  // Followed through any junction: the guard compares where the executable really is.
  const Result<native::HeldDirectory> executable =
      native::HeldDirectory::Open(executable_folder_, native::FinalPath::kFollow);
  if (!executable) {
    return std::unexpected(executable.error());
  }
  // Not comparable (one path a volume GUID name) counts as inside: refused.
  if (parent->IsAtOrUnder(*executable).value_or(true)) {
    return std::unexpected(Error::Win32(
        kBadPathname,
        std::format(L"{}: in the executable's folder {}", folder_, executable->path())));
  }
  // Another process of the user can plant a junction here; nothing is read or written through
  // one.
  Result<native::HeldDirectory> held = native::HeldDirectory::OpenIn(
      *parent, kInstalledName,
      create == Create::kIfMissing ? native::IfMissing::kCreate : native::IfMissing::kFail);
  if (!held) {
    return held;
  }
  // Local application data naming the executable's parent makes the settings folder the
  // executable's folder itself (C:\Program Files and C:\Program Files\QInternals).
  if (held->IsAtOrUnder(*executable).value_or(true)) {
    return std::unexpected(Error::Win32(
        kBadPathname, std::format(L"{}: the executable's folder or inside it", held->path())));
  }
  return held;
}

PortableLocation::PortableLocation(std::wstring executable_folder) noexcept
    : folder_(std::move(executable_folder)) {}

std::unique_ptr<SettingsLocation> PortableLocation::Clone() const {
  return std::make_unique<PortableLocation>(folder_);
}

Result<native::HeldDirectory> PortableLocation::Hold(Create /*create*/) const {
  return native::HeldDirectory::Open(folder_, native::FinalPath::kFollow);
}

LocationChoice ChooseLocation(const std::wstring& executable_folder,
                              const Result<std::wstring>& local_app_data,
                              std::shared_ptr<const RunUser> user) {
  for (const std::wstring_view marker : {kPortableMarker, kSettingsFileName}) {
    const Result<bool> found = IsFile(Join(executable_folder, marker));
    if (!found) {
      return std::unexpected(NoLocation{.error = found.error()});
    }
    if (*found) {
      return std::make_unique<PortableLocation>(executable_folder);
    }
  }
  if (!local_app_data) {
    return std::unexpected(NoLocation{.error = local_app_data.error()});
  }
  if (local_app_data->empty()) {
    return std::unexpected(
        NoLocation{.error = Error::Win32(kPathNotFound, L"no local application data folder")});
  }
  auto installed =
      std::make_unique<InstalledLocation>(*local_app_data, executable_folder, std::move(user));
  if (const Result<void> usable = installed->CheckUsable(); !usable) {
    return std::unexpected(NoLocation{.error = usable.error(), .unusable_folder = *local_app_data});
  }
  return installed;
}

LocationChoice SelectLocation() {
  const Result<std::wstring> executable_folder = native::ExecutableFolder();
  if (!executable_folder) {
    return std::unexpected(NoLocation{.error = executable_folder.error()});
  }
  return ChooseLocation(*executable_folder, native::LocalAppDataFolder(),
                        std::make_shared<const ProcessRunUser>());
}

}  // namespace qi::settings
