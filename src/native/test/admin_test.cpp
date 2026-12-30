// Admin lane: needs an elevated token.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// evntrace.h, aclapi.h and sddl.h need windows.h first.
#include <aclapi.h>
#include <evntrace.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "etw_owner_access.h"
#include "qi/native/devices.h"
#include "qi/native/elevation.h"
#include "qi/native/etw_owners.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/native/modules.h"
#include "qi/native/scoped_privilege.h"
#include "qi/native/text.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "token_privileges.h"

namespace qi::native {
namespace {

using test_support::HandleCountGuard;
using test_support::ScopedTempDir;
using test_util::PrivilegeEnabled;
using test_util::ProcessToken;
using test_util::SetPrivilege;

constexpr std::size_t kNameChars = 1024;
constexpr std::uint64_t kReadCap = 1024;  // Bytes the link tests read at most.

// EVENT_TRACE_PROPERTIES with room for the session and log file names.
struct SessionProperties {
  EVENT_TRACE_PROPERTIES properties;
  std::array<wchar_t, kNameChars> session_name;
  std::array<wchar_t, kNameChars> log_file_name;
};

// Properties for a real-time session, or for a sequential file session writing `log_file`.
[[nodiscard]] SessionProperties MakeProperties(const std::wstring& log_file = {}) {
  SessionProperties session{};
  session.properties.Wnode.BufferSize = sizeof(session);
  session.properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
  session.properties.Wnode.ClientContext = 1;  // Query performance counter time stamps.
  session.properties.LogFileMode =
      log_file.empty() ? EVENT_TRACE_REAL_TIME_MODE : EVENT_TRACE_FILE_MODE_SEQUENTIAL;
  session.properties.LoggerNameOffset = offsetof(SessionProperties, session_name);
  session.properties.LogFileNameOffset = offsetof(SessionProperties, log_file_name);
  std::copy_n(log_file.begin(), std::min(log_file.size(), kNameChars - 1),
              session.log_file_name.begin());
  return session;
}

// The session QInternals-Test-<pid>-<suffix>, owned; empty when StartTraceW fails.
[[nodiscard]] EtwSession StartTestSession(const std::wstring& log_file = {}, int suffix = 0) {
  std::wstring name = std::format(L"QInternals-Test-{}-{}", GetCurrentProcessId(), suffix);
  SessionProperties properties = MakeProperties(log_file);
  CONTROLTRACE_ID handle = 0;
  if (StartTraceW(&handle, name.c_str(), &properties.properties) != ERROR_SUCCESS) {
    return {};
  }
  return detail::EtwOwnerAccess::AdoptSession(handle, std::move(name));
}

// ControlTraceW(EVENT_TRACE_CONTROL_QUERY) by name: ERROR_SUCCESS while the session runs.
[[nodiscard]] ULONG QuerySession(const std::wstring& name) {
  SessionProperties properties = MakeProperties();
  return ControlTraceW(0, name.c_str(), &properties.properties, EVENT_TRACE_CONTROL_QUERY);
}

TEST(AdminTest, TokenIsElevated) {
  const Result<Elevation> elevation = QueryElevation();
  ASSERT_TRUE(elevation.has_value()) << elevation.error().ToString();
  EXPECT_TRUE(elevation->elevated);
}

TEST(AdminTest, DebugPrivilegeEnablesAndRestores) {
  const wil::unique_handle token = ProcessToken();
  const std::optional<bool> before = PrivilegeEnabled(token.get(), SE_DEBUG_NAME);
  ASSERT_TRUE(before.has_value()) << "the elevated token does not hold SeDebugPrivilege";
  // An elevated shell can pass the privilege on enabled; disabled first, the restore is visible.
  const auto restore =
      wil::scope_exit([&before] { static_cast<void>(SetPrivilege(SE_DEBUG_NAME, *before)); });
  ASSERT_TRUE(SetPrivilege(SE_DEBUG_NAME, false));
  {
    const Result<ScopedPrivilege> debug = ScopedPrivilege::Enable(Privilege::kDebug);
    ASSERT_TRUE(debug.has_value()) << debug.error().ToString();
    EXPECT_EQ(PrivilegeEnabled(token.get(), SE_DEBUG_NAME), true);
  }
  EXPECT_EQ(PrivilegeEnabled(token.get(), SE_DEBUG_NAME), false);
}

TEST(AdminTest, EtwSessionStopsWhenDestroyed) {
  // The first ETW calls load and open what later calls reuse.
  ASSERT_TRUE(StartTestSession().IsOpen());
  const HandleCountGuard guard;
  std::wstring name;
  {
    EtwSession session = StartTestSession();
    ASSERT_TRUE(session.IsOpen());
    name = session.name();
    EXPECT_EQ(QuerySession(name), static_cast<ULONG>(ERROR_SUCCESS));
    const EtwSession moved = std::move(session);
    EXPECT_TRUE(moved.IsOpen());
  }
  EXPECT_EQ(QuerySession(name), static_cast<ULONG>(ERROR_WMI_INSTANCE_NOT_FOUND));
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

// A stop by name releases the session: neither Stop nor the destructor uses its handle again.
TEST(AdminTest, EtwSessionStopByNameReleasesTheSession) {
  EtwSession session = StartTestSession();
  ASSERT_TRUE(session.IsOpen());
  const Result<void> stopped = session.StopByName();
  ASSERT_TRUE(stopped.has_value()) << stopped.error().ToString();
  EXPECT_FALSE(session.IsOpen());
  EXPECT_EQ(QuerySession(session.name()), static_cast<ULONG>(ERROR_WMI_INSTANCE_NOT_FOUND));
  EXPECT_TRUE(session.StopByName().has_value());
  EXPECT_TRUE(session.Stop().has_value());
}

TEST(AdminTest, EtwSessionMoveAssignmentStopsTheTarget) {
  EtwSession target = StartTestSession({}, 1);
  ASSERT_TRUE(target.IsOpen());
  const std::wstring replaced = target.name();
  EtwSession source = StartTestSession({}, 2);
  ASSERT_TRUE(source.IsOpen());
  const std::wstring kept = source.name();
  target = std::move(source);
  EXPECT_EQ(QuerySession(replaced), static_cast<ULONG>(ERROR_WMI_INSTANCE_NOT_FOUND));
  EXPECT_EQ(QuerySession(kept), static_cast<ULONG>(ERROR_SUCCESS));
  EXPECT_EQ(target.name(), kept);
}

// ProcessTrace on a handle CloseTrace has released fails with ERROR_INVALID_HANDLE.
[[nodiscard]] ULONG ProcessClosed(std::uint64_t handle) {
  PROCESSTRACE_HANDLE handles = handle;
  return ProcessTrace(&handles, 1, nullptr, nullptr);
}

// A file consumer with no callbacks: OpenTraceW reads the header; nothing is processed.
class EtwTraceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    log_file_ = (dir_.path() / L"mock.etl").wstring();
    const EtwSession writer = StartTestSession(log_file_);
    ASSERT_TRUE(writer.IsOpen());
    log_.LogFileName = log_file_.data();
    // The first consumer opens what later ones reuse.
    const EtwTrace first = Open();
    ASSERT_TRUE(first.IsOpen()) << "OpenTraceW failed: " << GetLastError();
  }

  [[nodiscard]] EtwTrace Open() { return detail::EtwOwnerAccess::AdoptTrace(OpenTraceW(&log_)); }

 private:
  ScopedTempDir dir_;
  std::wstring log_file_;
  EVENT_TRACE_LOGFILEW log_{};
};

TEST_F(EtwTraceTest, ClosesWhenDestroyed) {
  const HandleCountGuard guard;
  std::uint64_t handle = EtwTrace::kInvalid;
  {
    EtwTrace trace = Open();
    ASSERT_TRUE(trace.IsOpen()) << "OpenTraceW failed: " << GetLastError();
    handle = trace.handle();
    const EtwTrace moved = std::move(trace);
    EXPECT_TRUE(moved.IsOpen());
  }
  EXPECT_EQ(ProcessClosed(handle), static_cast<ULONG>(ERROR_INVALID_HANDLE));
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

TEST_F(EtwTraceTest, MoveAssignmentClosesTheTarget) {
  EtwTrace target = Open();
  ASSERT_TRUE(target.IsOpen()) << "OpenTraceW failed: " << GetLastError();
  const std::uint64_t replaced = target.handle();
  EtwTrace source = Open();
  ASSERT_TRUE(source.IsOpen()) << "OpenTraceW failed: " << GetLastError();
  const std::uint64_t kept = source.handle();
  target = std::move(source);
  EXPECT_EQ(target.handle(), kept);
  EXPECT_EQ(ProcessClosed(replaced), static_cast<ULONG>(ERROR_INVALID_HANDLE));
}

// A file symbolic link: an elevated token holds SeCreateSymbolicLinkPrivilege, so creating one
// here needs no developer mode, and a failure (1314 included) fails the test with its code. Reads
// and appends refuse it, and its target is untouched.
TEST(AdminTest, AFileSymbolicLinkIsRefused) {
  const ScopedTempDir dir;
  const std::wstring target = (dir.path() / L"elsewhere.txt").wstring();
  const std::wstring link = (dir.path() / L"qi.log").wstring();
  const std::string keep = "keep";
  ASSERT_TRUE(WriteFileReplacing(target, std::as_bytes(std::span(keep))));
  const BOOL created = CreateSymbolicLinkW(link.c_str(), target.c_str(), 0);
  const DWORD error = GetLastError();
  ASSERT_NE(created, 0) << "CreateSymbolicLinkW failed with " << error;
  const Result<std::vector<std::byte>> read = ReadFileCapped(link, kReadCap);
  ASSERT_FALSE(read);
  EXPECT_EQ(read.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  const Result<HeldDirectory> folder = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(folder) << folder.error().ToString();
  const Result<AppendFile> append = AppendFile::Open(*folder, L"qi.log");
  ASSERT_FALSE(append);
  EXPECT_EQ(append.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  const std::optional<std::vector<std::byte>> kept =
      test_support::ValueOf(ReadFileCapped(target, kReadCap));
  EXPECT_EQ(kept.value_or(std::vector<std::byte>{}).size(), keep.size());
}

// The SDDL of the DACLs the tests give a folder.
constexpr const wchar_t* kEveryone = L"D:P(A;OICI;FA;;;WD)";
// Read, delete and write attributes, without WRITE_DAC.
constexpr const wchar_t* kNoWriteDac = L"D:P(A;OICI;0x130189;;;WD)";
constexpr const wchar_t* kOther = L"S-1-5-21-1000-2000-3000-1001";
// What CreateOwnerOnly gives a folder it makes for kOther.
constexpr const wchar_t* kOtherOnly = L"D:P(A;OICI;FA;;;S-1-5-21-1000-2000-3000-1001)";
constexpr const wchar_t* kAdministrators = L"S-1-5-32-544";
constexpr const wchar_t* kSystem = L"S-1-5-18";

// `folder`\logs, made here, through a handle opened before its owner and DACL change: what that
// handle may do no longer depends on them. The destructor admits everyone again, for the clean-up.
class LogsFolder {
 public:
  explicit LogsFolder(const std::filesystem::path& folder) {
    const std::wstring path = (folder / L"logs").wstring();
    std::error_code failed;  // None for a folder that exists.
    std::filesystem::create_directory(path, failed);
    EXPECT_FALSE(failed);
    handle_.reset(CreateFileW(path.c_str(), READ_CONTROL | WRITE_DAC | WRITE_OWNER,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    EXPECT_TRUE(handle_);
  }
  LogsFolder(const LogsFolder&) = delete;
  LogsFolder& operator=(const LogsFolder&) = delete;
  LogsFolder(LogsFolder&&) = delete;
  LogsFolder& operator=(LogsFolder&&) = delete;
  ~LogsFolder() { EXPECT_TRUE(SetDacl(kEveryone)); }

  // An owner outside the token needs SeRestorePrivilege. Enabled, it or SeBackupPrivilege would let
  // the opens under test past the DACL, so both are disabled after it.
  [[nodiscard]] bool SetOwner(const wchar_t* sid) {
    wil::unique_hlocal owner;
    if (!handle_ || ConvertStringSidToSidW(sid, owner.put()) == 0 ||
        !SetPrivilege(SE_RESTORE_NAME, true)) {
      return false;
    }
    const DWORD status = SetSecurityInfo(handle_.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                                         owner.get(), nullptr, nullptr, nullptr);
    return SetPrivilege(SE_RESTORE_NAME, false) && SetPrivilege(SE_BACKUP_NAME, false) &&
           status == ERROR_SUCCESS;
  }

  [[nodiscard]] bool SetDacl(const wchar_t* sddl) {
    wil::unique_hlocal descriptor;
    if (!handle_ || ConvertStringSecurityDescriptorToSecurityDescriptorW(
                        sddl, SDDL_REVISION_1, descriptor.put(), nullptr) == 0) {
      return false;
    }
    // SetSecurityInfo would also open the folder to list what inherits from it.
    return descriptor &&
           SetKernelObjectSecurity(handle_.get(),
                                   DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                   descriptor.get()) != 0;
  }

  // The DACL as SDDL, and the owner's SID; empty when they cannot be read.
  [[nodiscard]] std::pair<std::wstring, std::wstring> Read() const {
    PSID owner = nullptr;
    wil::unique_hlocal descriptor;
    if (!handle_ || GetSecurityInfo(handle_.get(), SE_FILE_OBJECT,
                                    OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
                                    nullptr, nullptr, nullptr, descriptor.put()) != ERROR_SUCCESS) {
      return {};
    }
    wil::unique_hlocal_string dacl;
    wil::unique_hlocal_string sid;
    if (!descriptor || owner == nullptr ||
        ConvertSecurityDescriptorToStringSecurityDescriptorW(descriptor.get(), SDDL_REVISION_1,
                                                             DACL_SECURITY_INFORMATION, dacl.put(),
                                                             nullptr) == 0 ||
        ConvertSidToStringSidW(owner, sid.put()) == 0 || !dacl || !sid) {
      return {};
    }
    return {dacl.get(), sid.get()};
  }

 private:
  wil::unique_hfile handle_;
};

// CreateOwnerOnly for `folder`\logs; its error, or nullopt when the folder was taken.
[[nodiscard]] std::optional<Error> TakeLogs(const std::filesystem::path& folder) {
  const Result<HeldDirectory> parent = HeldDirectory::Open(folder.wstring());
  if (!parent) {
    return parent.error();
  }
  const Result<HeldDirectory> logs = HeldDirectory::CreateOwnerOnly(*parent, L"logs");
  return logs ? std::nullopt : std::optional(logs.error());
}

// A `logs` folder another account made is refused and left as it is, whatever it admits: the reason
// is its owner, or that the owner cannot be read.
TEST(AdminTest, AnOwnerOnlyFolderOfAnotherAccountIsRefused) {
  struct Case {
    const wchar_t* dacl;
    std::uint32_t code;
    const wchar_t* text;
  };
  for (const Case& refused :
       {Case{.dacl = kEveryone, .code = ERROR_INVALID_OWNER, .text = kOther},
        Case{.dacl = kNoWriteDac, .code = ERROR_INVALID_OWNER, .text = kOther},
        Case{
            .dacl = kOtherOnly, .code = ERROR_ACCESS_DENIED, .text = L"another account can own"}}) {
    const ScopedTempDir dir;
    LogsFolder logs(dir.path());
    ASSERT_TRUE(logs.SetOwner(kOther));
    ASSERT_TRUE(logs.SetDacl(refused.dacl));
    const std::pair<std::wstring, std::wstring> before = logs.Read();
    ASSERT_EQ(before.second, kOther);
    const std::optional<Error> error = TakeLogs(dir.path());
    if (!error) {
      ADD_FAILURE() << "taken: " << refused.dacl;
      continue;
    }
    EXPECT_EQ(error->code(), refused.code) << refused.dacl;
    EXPECT_NE(error->ToString().find(refused.text), std::wstring::npos) << error->ToString();
    EXPECT_EQ(logs.Read(), before);
  }
}

// The owner stays.
TEST(AdminTest, AnOwnerOnlyFolderOfAdministratorsOrSystemIsTaken) {
  for (const wchar_t* owner : {kAdministrators, kSystem}) {
    const ScopedTempDir dir;
    LogsFolder logs(dir.path());
    ASSERT_TRUE(logs.SetOwner(owner));
    const std::optional<Error> error = TakeLogs(dir.path());
    EXPECT_FALSE(error) << (error ? error->ToString() : std::wstring());
    EXPECT_TRUE(HasOwnerOnlyAcl((dir.path() / L"logs").wstring()).value_or(false));
    EXPECT_EQ(logs.Read().second, owner);
  }
}

TEST(AdminTest, AFolderOfAGroupDoesNotBelongToTheUser) {
  for (const wchar_t* owner : {kAdministrators, kSystem}) {
    const ScopedTempDir dir;
    LogsFolder logs(dir.path());
    ASSERT_TRUE(logs.SetOwner(owner));
    const Result<HeldDirectory> held = HeldDirectory::Open((dir.path() / L"logs").wstring());
    ASSERT_TRUE(held) << held.error().ToString();
    const Result<bool> belongs = held->BelongsToUser();
    ASSERT_TRUE(belongs) << belongs.error().ToString();
    EXPECT_FALSE(*belongs) << owner;
  }
}

// Not the token's default owner, which in an elevated run can be a group.
TEST(AdminTest, ANewOwnerOnlyFolderBelongsToTheUser) {
  const ScopedTempDir dir;
  const std::optional<Error> error = TakeLogs(dir.path());
  ASSERT_FALSE(error) << (error ? error->ToString() : std::wstring());
  const Result<std::wstring> user = CurrentUserSidText();
  ASSERT_TRUE(user);
  EXPECT_EQ(LogsFolder(dir.path()).Read().second, *user);
}

// Elevated with SeDebugPrivilege enabled, as qi.exe and qinternals.exe run, the driver list carries
// bases and names; the kernel comes first.
TEST(AdminTest, KernelDriversHaveBasesAndPaths) {
  const Result<ScopedPrivilege> debug = ScopedPrivilege::Enable(Privilege::kDebug);
  ASSERT_TRUE(debug.has_value()) << debug.error().ToString();
  const Result<std::vector<KernelDriver>> drivers = ReadKernelDrivers();
  ASSERT_TRUE(drivers) << drivers.error().ToString();
  ASSERT_FALSE(drivers->empty());
  EXPECT_NE(drivers->front().base, 0U);
  EXPECT_TRUE(ContainsIgnoringCase(drivers->front().path, L"ntoskrnl")) << drivers->front().path;
}

}  // namespace
}  // namespace qi::native
