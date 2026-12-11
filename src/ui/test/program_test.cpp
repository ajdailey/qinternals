// RunProgram on the test thread with a start-up that fails before it reads or writes anything: the
// exit code, the reason on a redirected stderr, and SeDebugPrivilege enabled by then.

#include "program.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/scoped_privilege.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::ui::test {
namespace {

using native::Privilege;
using native::PrivilegeState;

[[noreturn]] void FailStart() { throw std::runtime_error("planted start-up failure"); }

TEST(ProgramTest, AStartUpThatThrowsExitsWith1AndWritesWhy) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path errors = dir.path() / L"stderr.txt";
  int exit_code = 0;
  {
    const wil::unique_hfile file(CreateFileW(errors.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                             nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(file);
    const HANDLE before = GetStdHandle(STD_ERROR_HANDLE);
    ASSERT_NE(SetStdHandle(STD_ERROR_HANDLE, file.get()), 0);
    const auto restore =
        wil::scope_exit([before] { static_cast<void>(SetStdHandle(STD_ERROR_HANDLE, before)); });
    exit_code = RunProgram({}, SW_HIDE, FailStart);
  }
  EXPECT_EQ(exit_code, 1);
  std::ifstream written(errors, std::ios::binary);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(written), std::istreambuf_iterator<char>()),
            "qinternals: no window opened: planted start-up failure\r\n");
}

// Disables SeDebugPrivilege in the process token; false when the token does not hold it. The shell
// that starts the tests can pass it on enabled, which would hide a start-up that does not enable
// it.
[[nodiscard]] bool DisableDebugPrivilege() {
  wil::unique_handle token;
  TOKEN_PRIVILEGES change{};
  change.PrivilegeCount = 1;
  return OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, token.put()) != 0 &&
         LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &change.Privileges[0].Luid) != 0 &&
         AdjustTokenPrivileges(token.get(), FALSE, &change, 0, nullptr, nullptr) != 0 &&
         GetLastError() == ERROR_SUCCESS;
}

// The privilege's state in the process token; nullopt when the query failed.
[[nodiscard]] std::optional<PrivilegeState> DebugPrivilege() {
  const Result<PrivilegeState> state = native::QueryPrivilegeState(Privilege::kDebug);
  return state ? std::optional(*state) : std::nullopt;
}

// In a run that is not elevated the token does not hold the privilege, before or after.
TEST(ProgramTest, TheStartUpEnablesSeDebugPrivilegeFirst) {
  const bool held = DisableDebugPrivilege();
  const PrivilegeState before = held ? PrivilegeState::kDisabled : PrivilegeState::kNotHeld;
  ASSERT_EQ(DebugPrivilege(), before);
  std::optional<PrivilegeState> during;
  EXPECT_EQ(RunProgram({}, SW_HIDE,
                       [&during] {
                         during = DebugPrivilege();
                         FailStart();
                       }),
            1);
  EXPECT_EQ(during, held ? PrivilegeState::kEnabled : PrivilegeState::kNotHeld);
  EXPECT_EQ(DebugPrivilege(), before) << "a start-up that failed gives it back";
}

}  // namespace
}  // namespace qi::ui::test
