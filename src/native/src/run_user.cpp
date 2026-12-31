#include "qi/native/run_user.h"

#include <expected>
#include <format>
#include <string>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/elevation.h"
#include "qi/native/folders.h"
#include "qi/native/known_folder.h"

namespace qi::native {

Result<bool> ProcessRunUser::Elevated() const {
  return QueryElevation().transform([](const Elevation& elevation) { return elevation.elevated; });
}

Result<std::wstring> ProcessRunUser::ProfileFolder() const { return UserProfileFolder(); }

Result<bool> ProcessRunUser::Owns(const HeldDirectory& folder) const {
  return folder.BelongsToUser();
}

Result<void> CheckFolderOfUser(const HeldDirectory& folder, const RunUser& user) {
  if (!user.Elevated().value_or(true)) {
    return {};
  }
  // Followed: the list of profiles names it, and a computer can keep the profiles behind a link.
  const Result<HeldDirectory> profile = user.ProfileFolder().and_then(
      [](const std::wstring& path) { return HeldDirectory::Open(path, FinalPath::kFollow); });
  if (profile && folder.IsAtOrUnder(*profile).value_or(false)) {
    return {};
  }
  const Result<bool> owned = user.Owns(folder);
  if (owned.value_or(false)) {
    return {};
  }
  return std::unexpected(Error::Win32(
      kFolderNotOfUser,
      std::format(
          L"{}: not used as administrator: not in the user's profile folder{} and not owned "
          L"by the user{}",
          folder.path(),
          profile ? std::wstring() : std::format(L" ({})", profile.error().ToString()),
          owned ? std::wstring() : std::format(L" ({})", owned.error().ToString()))));
}

}  // namespace qi::native
