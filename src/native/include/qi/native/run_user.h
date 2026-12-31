#pragma once

#include <cstdint>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/folders.h"

namespace qi::native {

// The user this run acts for, as CheckFolderOfUser asks about it. Shared by threads.
class RunUser {
 public:
  RunUser() = default;
  RunUser(const RunUser&) = delete;
  RunUser& operator=(const RunUser&) = delete;
  RunUser(RunUser&&) = delete;
  RunUser& operator=(RunUser&&) = delete;
  virtual ~RunUser() = default;

  // Whether the run has administrator rights.
  [[nodiscard]] virtual Result<bool> Elevated() const = 0;
  // The user's profile folder, from a source the user cannot change without those rights.
  [[nodiscard]] virtual Result<std::wstring> ProfileFolder() const = 0;
  // Whether `folder` belongs to the user, not to a group.
  [[nodiscard]] virtual Result<bool> Owns(const HeldDirectory& folder) const = 0;
};

// The user of the process token.
class ProcessRunUser final : public RunUser {
 public:
  [[nodiscard]] Result<bool> Elevated() const override;
  [[nodiscard]] Result<std::wstring> ProfileFolder() const override;
  [[nodiscard]] Result<bool> Owns(const HeldDirectory& folder) const override;
};

// CheckFolderOfUser's code for a folder that is not the user's: ERROR_INVALID_OWNER.
inline constexpr std::uint32_t kFolderNotOfUser = 1307;

// Whether the run may create something in `folder`, whose path the user's settings or registry
// values chose: always without administrator rights; with them, or when they cannot be read, only
// in the user's profile folder or in a folder that belongs to the user. Otherwise
// kFolderNotOfUser: any program of the user can change those values, and must not reach through
// this run where it cannot write itself. A fact that cannot be read counts against the folder.
[[nodiscard]] Result<void> CheckFolderOfUser(const HeldDirectory& folder, const RunUser& user);

}  // namespace qi::native
