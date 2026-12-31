#pragma once

// A user whose rights, profile folder and ownership a test sets.

#include <cstdint>
#include <expected>
#include <memory>
#include <string>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/folders.h"
#include "qi/native/run_user.h"

namespace qi::test_support {

// Answers as it is told, and counts the questions about the folder. Without a profile folder, not
// elevated and the owner of nothing until a test says otherwise.
class FakeRunUser final : public native::RunUser {
 public:
  static constexpr std::uint32_t kNoProfile = 2;

  [[nodiscard]] Result<bool> Elevated() const override { return elevated; }
  [[nodiscard]] Result<std::wstring> ProfileFolder() const override {
    ++asked;
    return profile;
  }
  [[nodiscard]] Result<bool> Owns(const native::HeldDirectory& folder) const override {
    ++asked;
    owner_of = folder.path();
    return owns;
  }

  Result<bool> elevated = false;
  Result<std::wstring> profile = std::unexpected(Error::Win32(kNoProfile, L"mock profile"));
  Result<bool> owns = false;
  mutable int asked = 0;
  mutable std::wstring owner_of;
};

// A user without administrator rights.
[[nodiscard]] inline std::shared_ptr<const native::RunUser> UnelevatedUser() {
  return std::make_shared<FakeRunUser>();
}

}  // namespace qi::test_support
