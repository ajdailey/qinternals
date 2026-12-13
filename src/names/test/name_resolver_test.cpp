// NameResolver on this process's own handles: the exact name of each type, and the reason for
// each refusal.

#include "qi/names/name_resolver.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

#include "names_fixture.h"
#include "qi/names/name_sources.h"
#include "qi/native/elevation.h"
#include "qi/native/handles.h"
#include "qi/native/processes.h"
#include "qi/native/text.h"
#include "qi/paths/path_map.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/workers.h"

namespace qi::names {
namespace {

using test::AvailableReport;
using test::NamesOf;
using test::RefOf;
using test::TakeSnapshot;
using test_support::HandleCountGuard;
using test_support::RecordingLogSink;
using test_support::ScopedTempDir;
using test_support::SuspendedChild;

constexpr std::optional<std::int64_t> kUnchanged = 0;
// Past any handle table this process grows: DuplicateHandle reports ERROR_INVALID_HANDLE.
constexpr std::uint64_t kNeverAllocated = 0x3FFFFFC;

class NameResolverTest : public ::testing::Test {
 protected:
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  // Named with the available sources over a snapshot taken now.
  [[nodiscard]] HandleName NameOf(HANDLE handle) {
    const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
    const std::optional<HandleRef> ref = RefOf(*taken, handle);
    if (!ref) {
      ADD_FAILURE() << "no snapshot row for the handle";
      return {};
    }
    NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                          test::LocalAccounts());
    return resolver.Resolve(*ref, std::stop_token());
  }

  [[nodiscard]] workers::TerminableWorker& worker() { return *worker_; }

  [[nodiscard]] static std::wstring SelfLabel() {
    return std::format(L"qi_names_test.exe({})", GetCurrentProcessId());
  }

 private:
  RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  workers::TerminableWorker* worker_ = &workers_.Terminable(L"names");
};

TEST_F(NameResolverTest, AFileHasItsNtPath) {
  paths::PathMap paths(std::make_unique<paths::SystemDeviceSource>());
  const ScopedTempDir directory;
  const std::filesystem::path path = directory.path() / L"mock.txt";
  const HandleCountGuard guard;
  {
    const wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_DELETE,
                                             nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(file);
    const HandleName name = NameOf(file.get());
    EXPECT_EQ(name.reason, NameReason::kNone) << name.detail;
    EXPECT_TRUE(name.name.starts_with(L"\\Device\\")) << name.name;
    EXPECT_TRUE(native::EqualsIgnoringCase(paths.ToDisplay(name.name), path.wstring()))
        << name.name;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// NtQueryObject names a handle opened as \\.\pipe\ itself, so the device-name fallback does not
// run. One run before the guard: a first use can keep a handle for the process life (Delta 1
// without it, 26100).
TEST_F(NameResolverTest, ThePipeRootHasItsObjectName) {
  const auto open_root = [] {
    return wil::unique_hfile(CreateFileW(L"\\\\.\\pipe\\", GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                         0, nullptr));
  };
  {
    const wil::unique_hfile warm = open_root();
    ASSERT_TRUE(warm);
    static_cast<void>(NameOf(warm.get()));
  }
  const HandleCountGuard guard;
  {
    const wil::unique_hfile pipes = open_root();
    ASSERT_TRUE(pipes);
    EXPECT_EQ(
        NameOf(pipes.get()),
        (HandleName{.name = L"\\Device\\NamedPipe\\", .reason = NameReason::kNone, .detail = {}}));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST_F(NameResolverTest, AKeyHasItsFullNtName) {
  const Result<native::UserSid> user = native::ProcessHandle::Current().User();
  ASSERT_TRUE(user);
  // The first open under a predefined key keeps a handle to that key for the process life.
  {
    wil::unique_hkey warm;
    ASSERT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software", 0, KEY_QUERY_VALUE, warm.put()),
              ERROR_SUCCESS);
  }
  const HandleCountGuard guard;
  {
    wil::unique_hkey key;
    ASSERT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software", 0, KEY_QUERY_VALUE, key.put()),
              ERROR_SUCCESS);
    const HandleName name = NameOf(key.get());
    EXPECT_EQ(name.reason, NameReason::kNone) << name.detail;
    EXPECT_TRUE(
        native::EqualsIgnoringCase(name.name, L"\\REGISTRY\\USER\\" + user->text + L"\\Software"))
        << name.name;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST_F(NameResolverTest, ProcessAndThreadHandlesNameTheirTargets) {
  const HandleCountGuard guard;
  {
    const wil::unique_handle process(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId()));
    const wil::unique_handle own_thread(
        OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId()));
    ASSERT_TRUE(process && own_thread);
    EXPECT_EQ(NameOf(process.get()).name, SelfLabel());
    EXPECT_EQ(NameOf(own_thread.get()).name,
              std::format(L"{}: {}", SelfLabel(), GetCurrentThreadId()));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST_F(NameResolverTest, ATokenHasItsAccountAndLogonId) {
  wil::unique_handle token;
  ASSERT_NE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()), FALSE);
  const Result<native::TokenIdentity> identity = native::TokenIdentityOfHandle(token.get());
  ASSERT_TRUE(identity);
  // The first lookup can open an LSA binding the process keeps.
  const Result<std::wstring> account = native::AccountNameOfSid(identity->user.binary);
  ASSERT_TRUE(account);
  const HandleCountGuard guard;
  EXPECT_EQ(NameOf(token.get()).name, std::format(L"{}:{:x}", *account, identity->logon_id));
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST_F(NameResolverTest, ANamedSectionHasItsObjectName) {
  const std::wstring object = std::format(L"QInternalsNamesTest-{}", GetCurrentProcessId());
  const HandleCountGuard guard;
  {
    const wil::unique_handle section(CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 4096, (L"Local\\" + object).c_str()));
    ASSERT_TRUE(section);
    const HandleName name = NameOf(section.get());
    EXPECT_EQ(name.reason, NameReason::kNone) << name.detail;
    EXPECT_TRUE(name.name.ends_with(L"\\BaseNamedObjects\\" + object)) << name.name;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST_F(NameResolverTest, AnUnnamedEventHasNoNameAndNoReason) {
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    ASSERT_TRUE(event);
    EXPECT_EQ(NameOf(event.get()), HandleName{});
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// A holder whose create time differs from the snapshot's or is unknown, one that is gone, a value
// that holds no handle, and a value that holds an object of another type than the snapshot's.
TEST_F(NameResolverTest, ExitedHoldersAndClosedHandlesGiveTheirReasons) {
  // A process that has ended, ended before the guard: creating one opens handles later creations
  // reuse.
  SuspendedChild child;
  ASSERT_TRUE(child.started());
  const std::uint32_t child_pid = child.id();
  const Result<native::ProcessTimes> child_times =
      native::ProcessHandle::Open(child_pid, native::ProcessAccess::kQueryLimited)
          .and_then([](const native::ProcessHandle& process) { return process.Times(); });
  ASSERT_TRUE(child_times);
  child.End();
  // The first open under a predefined key keeps a handle to that key for the process life.
  {
    wil::unique_hkey warm;
    ASSERT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software", 0, KEY_QUERY_VALUE, warm.put()),
              ERROR_SUCCESS);
  }
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    wil::unique_hkey key;
    ASSERT_TRUE(event);
    ASSERT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software", 0, KEY_QUERY_VALUE, key.put()),
              ERROR_SUCCESS);
    const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
    const std::optional<HandleRef> found = RefOf(*taken, event.get());
    const std::optional<HandleRef> key_found = RefOf(*taken, key.get());
    ASSERT_TRUE(found.has_value());
    ASSERT_TRUE(key_found.has_value());
    const HandleRef ref = *found;
    const std::uint16_t key_type = key_found.value_or(HandleRef{}).type_index;
    NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                          test::LocalAccounts());
    // The holder is opened and cached before any handle below is closed, so the open cannot take a
    // freed value.
    EXPECT_EQ(resolver.Resolve(ref, std::stop_token()).reason, NameReason::kNone);

    HandleRef reused = ref;
    ++reused.process.create_time;
    EXPECT_EQ(resolver.Resolve(reused, std::stop_token()).reason, NameReason::kProcessExited);
    // A Toolhelp32 list gives no create time: the holder is still named.
    HandleRef toolhelp = ref;
    toolhelp.process.create_time = 0;
    EXPECT_EQ(resolver.Resolve(toolhelp, std::stop_token()).reason, NameReason::kNone);
    // A PID the process list lacked is refused without an open.
    HandleRef unlisted = ref;
    unlisted.process.create_time = 0;
    unlisted.listed = false;
    unlisted.process.pid = ref.process.pid + 4;  // Another holder key than the one above.
    EXPECT_EQ(resolver.Resolve(unlisted, std::stop_token()).reason, NameReason::kProcessExited);

    HandleRef retyped = ref;
    retyped.type_index = key_type;
    EXPECT_EQ(resolver.Resolve(retyped, std::stop_token()).reason, NameReason::kHandleClosed);

    const HandleRef gone{.process = {.pid = child_pid, .create_time = child_times->create},
                         .listed = true,
                         .handle = ref.handle,
                         .type_index = ref.type_index};
    EXPECT_EQ(resolver.Resolve(gone, std::stop_token()).reason, NameReason::kProcessExited);

    // A value no handle holds, rather than one freed here: a freed value can be handed out again.
    HandleRef closed_ref = ref;
    closed_ref.handle = kNeverAllocated;
    EXPECT_EQ(resolver.Resolve(closed_ref, std::stop_token()).reason, NameReason::kHandleClosed);

    std::stop_source stop;
    stop.request_stop();
    const HandleName canceled = resolver.Resolve(ref, stop.get_token());
    EXPECT_EQ(canceled.reason, NameReason::kFailed);
    EXPECT_TRUE(canceled.detail.contains(L"1223")) << canceled.detail;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// csrss.exe runs protected: no token may duplicate its handles. A token that is not elevated may
// not open it at all.
TEST_F(NameResolverTest, AProtectedHoldersHandlesSayProtected) {
  const Result<native::Elevation> elevation = native::QueryElevation();
  ASSERT_TRUE(elevation);
  const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
  const auto csrss = std::ranges::find_if(taken->processes, [](const snapshot::HandleProcess& p) {
    return native::EqualsIgnoringCase(p.name, L"csrss.exe");
  });
  ASSERT_NE(csrss, taken->processes.end());
  const auto row = std::ranges::find(taken->rows, csrss->key, &snapshot::HandleRow::process);
  ASSERT_NE(row, taken->rows.end());
  const HandleCountGuard guard;
  NameReason reason = NameReason::kNone;
  {
    NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                          test::LocalAccounts());
    reason = resolver
                 .Resolve({.process = row->process,
                           .listed = row->listed,
                           .handle = row->handle,
                           .type_index = row->type_index},
                          std::stop_token())
                 .reason;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
  if (elevation->elevated) {
    EXPECT_EQ(reason, NameReason::kProtected);
  } else {
    EXPECT_TRUE(reason == NameReason::kProtected || reason == NameReason::kAccessDenied);
  }
}

TEST_F(NameResolverTest, UnavailableInterfacesGiveTheProbesReason) {
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    ASSERT_TRUE(event);
    const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
    const std::optional<HandleRef> ref = RefOf(*taken, event.get());
    ASSERT_TRUE(ref);
    NameResolver resolver(ChooseNameSources(native::ProbeReport{}, worker()), NamesOf(taken),
                          test::LocalAccounts());
    EXPECT_EQ(resolver.types_error().value_or(Error::Win32(0, L"read")).code(), 50U);
    EXPECT_EQ(
        resolver.Resolve(*ref, std::stop_token()),
        (HandleName{.name = {}, .reason = NameReason::kUnavailable, .detail = L"not probed"}));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

}  // namespace
}  // namespace qi::names
