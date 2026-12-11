// Each owner type against the failure value of the API that returns its resource, and the
// process handle count back at its start value once the owner releases the resource.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// evntrace.h and tlhelp32.h need windows.h first.
#include <evntrace.h>
#include <tlhelp32.h>

#include <cstdint>
#include <optional>
#include <string>

#include "etw_owner_access.h"
#include "qi/native/etw_owners.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

using test_support::HandleCountGuard;
using test_support::ScopedTempDir;

constexpr std::optional<std::int64_t> kOneMore = 1;
constexpr std::optional<std::int64_t> kUnchanged = 0;
constexpr SIZE_T kOnePage = 4096;
constexpr DWORD kMappingSize = 4096;

TEST(OwnersTest, ProcessHandleFailsWithNull) {
  // OpenProcess, like OpenThread, OpenProcessToken and CreateFileMappingW, fails with null.
  const wil::unique_handle failed(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, 0));
  EXPECT_EQ(failed.get(), nullptr);
  EXPECT_FALSE(failed);

  const HandleCountGuard guard;
  wil::unique_handle process(
      OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId()));
  ASSERT_TRUE(process);
  EXPECT_EQ(guard.Delta(), kOneMore);
  process.reset();
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(OwnersTest, FileHandleFailsWithInvalidHandleValue) {
  const ScopedTempDir dir;
  const std::wstring missing = (dir.path() / L"missing.txt").wstring();
  const wil::unique_hfile failed(CreateFileW(missing.c_str(), GENERIC_READ, 0, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  EXPECT_EQ(failed.get(), INVALID_HANDLE_VALUE);
  EXPECT_FALSE(failed);
  EXPECT_EQ(wil::unique_hfile().get(), INVALID_HANDLE_VALUE);

  const HandleCountGuard guard;
  const std::wstring created = (dir.path() / L"created.txt").wstring();
  wil::unique_hfile file(CreateFileW(created.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(file);
  EXPECT_EQ(guard.Delta(), kOneMore);
  file.reset();
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(OwnersTest, ToolhelpSnapshotFailsWithInvalidHandleValue) {
  const wil::unique_tool_help_snapshot failed(INVALID_HANDLE_VALUE);
  EXPECT_FALSE(failed);

  const HandleCountGuard guard;
  wil::unique_tool_help_snapshot snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(guard.Delta(), kOneMore);
  snapshot.reset();
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(OwnersTest, RegistryKeyFailsWithNull) {
  wil::unique_hkey failed;
  EXPECT_EQ(RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\QInternals-mock-missing-key", 0,
                          KEY_QUERY_VALUE, failed.put()),
            ERROR_FILE_NOT_FOUND);
  EXPECT_FALSE(failed);

  // The first open below a predefined key opens that key's handle, which stays open.
  wil::unique_hkey key;
  ASSERT_EQ(RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_QUERY_VALUE, key.put()),
            ERROR_SUCCESS);
  key.reset();
  const HandleCountGuard guard;
  ASSERT_EQ(RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_QUERY_VALUE, key.put()),
            ERROR_SUCCESS);
  EXPECT_EQ(guard.Delta(), kOneMore);
  key.reset();
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(OwnersTest, ModuleReferenceFailsWithNull) {
  wil::unique_hmodule failed;
  EXPECT_EQ(GetModuleHandleExW(0, L"qinternals-mock-missing.dll", failed.put()), FALSE);
  EXPECT_FALSE(failed);

  // GetModuleHandleExW without GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT adds a reference,
  // which FreeLibrary releases.
  wil::unique_hmodule module;
  ASSERT_NE(GetModuleHandleExW(0, L"kernel32.dll", module.put()), FALSE);
  EXPECT_EQ(module.get(), GetModuleHandleW(L"kernel32.dll"));
}

TEST(OwnersTest, MappedViewFailsWithNull) {
  const HandleCountGuard guard;
  // CreateFileMappingW fails with null, not INVALID_HANDLE_VALUE, so its owner is unique_handle.
  wil::unique_handle mapping(
      CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kMappingSize, nullptr));
  ASSERT_TRUE(mapping);
  {
    // A write view of a read-only mapping fails with ERROR_ACCESS_DENIED and returns null.
    const wil::unique_handle read_only(
        CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READONLY, 0, kMappingSize, nullptr));
    ASSERT_TRUE(read_only);
    const wil::unique_mapview_ptr<void> failed(
        MapViewOfFile(read_only.get(), FILE_MAP_WRITE, 0, 0, kOnePage));
    const DWORD error = GetLastError();
    EXPECT_EQ(failed.get(), nullptr);
    EXPECT_EQ(error, static_cast<DWORD>(ERROR_ACCESS_DENIED));
  }
  {
    const wil::unique_mapview_ptr<void> view(
        MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, kOnePage));
    ASSERT_NE(view.get(), nullptr);
    MEMORY_BASIC_INFORMATION region{};
    ASSERT_NE(VirtualQuery(view.get(), &region, sizeof(region)), 0U);
    EXPECT_EQ(region.State, static_cast<DWORD>(MEM_COMMIT));
  }
  EXPECT_EQ(guard.Delta(), kOneMore);
  mapping.reset();
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(OwnersTest, LocalMemoryFailsWithNull) {
  const wil::unique_hlocal failed;
  EXPECT_EQ(failed.get(), nullptr);
  const wil::unique_hlocal memory(LocalAlloc(LMEM_FIXED, kOnePage));
  EXPECT_TRUE(memory);
}

TEST(OwnersTest, ServiceHandleFailsWithNull) {
  // Service handles are RPC context handles, not kernel handles, so the handle count does not
  // show them.
  const wil::unique_schandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
  ASSERT_TRUE(manager);
  const wil::unique_schandle failed(
      OpenServiceW(manager.get(), L"QInternals-mock-missing-service", SERVICE_QUERY_STATUS));
  EXPECT_EQ(GetLastError(), static_cast<DWORD>(ERROR_SERVICE_DOES_NOT_EXIST));
  EXPECT_FALSE(failed);
}

TEST(OwnersTest, EtwOwnersStartEmpty) {
  EXPECT_EQ(EtwTrace::kInvalid, INVALID_PROCESSTRACE_HANDLE);
  const EtwSession session;
  EXPECT_FALSE(session.IsOpen());
  EXPECT_EQ(session.handle(), 0U);
  const EtwTrace trace;
  EXPECT_FALSE(trace.IsOpen());
  EXPECT_EQ(trace.handle(), INVALID_PROCESSTRACE_HANDLE);
  // Adopting the failure value owns nothing; the destructors call neither ControlTraceW nor
  // CloseTrace.
  const EtwSession no_session = detail::EtwOwnerAccess::AdoptSession(0, L"");
  EXPECT_FALSE(no_session.IsOpen());
  const EtwTrace no_trace = detail::EtwOwnerAccess::AdoptTrace(INVALID_PROCESSTRACE_HANDLE);
  EXPECT_FALSE(no_trace.IsOpen());
}

}  // namespace
}  // namespace qi::native
