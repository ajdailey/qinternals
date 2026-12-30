#include "qi/settings/run_user.h"

#include <string>

#include "qi/common/expected.h"
#include "qi/native/elevation.h"
#include "qi/native/folders.h"
#include "qi/native/known_folder.h"

namespace qi::settings {

Result<bool> ProcessRunUser::Elevated() const {
  return native::QueryElevation().transform(
      [](const native::Elevation& elevation) { return elevation.elevated; });
}

Result<std::wstring> ProcessRunUser::ProfileFolder() const { return native::UserProfileFolder(); }

Result<bool> ProcessRunUser::Owns(const native::HeldDirectory& folder) const {
  return folder.BelongsToUser();
}

}  // namespace qi::settings
