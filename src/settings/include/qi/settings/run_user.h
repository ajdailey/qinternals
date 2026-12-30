#pragma once

#include <string>

#include "qi/common/expected.h"
#include "qi/native/folders.h"

namespace qi::settings {

// The user this run acts for: what InstalledLocation asks before it uses a folder that the user's
// registry values chose. Shared by threads.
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
  [[nodiscard]] virtual Result<bool> Owns(const native::HeldDirectory& folder) const = 0;
};

// The user of the process token.
class ProcessRunUser final : public RunUser {
 public:
  [[nodiscard]] Result<bool> Elevated() const override;
  [[nodiscard]] Result<std::wstring> ProfileFolder() const override;
  [[nodiscard]] Result<bool> Owns(const native::HeldDirectory& folder) const override;
};

}  // namespace qi::settings
