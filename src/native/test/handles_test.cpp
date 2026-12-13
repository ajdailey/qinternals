// The handle table, object types, duplicates and names of handles.h against this process's own
// handles.

#include "qi/native/handles.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/native/processes.h"
#include "qi/native/text.h"
#include "qi/test_support/handle_count_guard.h"

namespace qi::native {
namespace {

using test_support::HandleCountGuard;

constexpr std::optional<std::int64_t> kUnchanged = 0;
constexpr DWORD kEventAccess = SYNCHRONIZE | EVENT_MODIFY_STATE;

[[nodiscard]] std::uint64_t ValueOfHandle(HANDLE handle) {
  return std::bit_cast<std::uintptr_t>(handle);
}

[[nodiscard]] const SystemHandle* FindOwn(const SystemHandleList& list, HANDLE handle) {
  const auto found = std::ranges::find_if(list.handles, [handle](const SystemHandle& entry) {
    return entry.pid == GetCurrentProcessId() && entry.value == ValueOfHandle(handle);
  });
  return found == list.handles.end() ? nullptr : &*found;
}

[[nodiscard]] std::optional<std::wstring> TypeName(const std::vector<ObjectType>& types,
                                                   std::uint16_t index) {
  const auto found = std::ranges::find(types, index, &ObjectType::index);
  return found == types.end() ? std::nullopt : std::optional<std::wstring>(found->name);
}

TEST(HandlesTest, TheTableHoldsThisProcessesEventWithItsType) {
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(CreateEventExW(nullptr, nullptr, 0, kEventAccess));
    ASSERT_TRUE(event);
    const Result<SystemHandleList> list = QuerySystemHandles();
    const Result<std::vector<ObjectType>> types = QueryObjectTypes();
    ASSERT_TRUE(list && types);
    const SystemHandle* entry = FindOwn(*list, event.get());
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->granted_access, kEventAccess);
    EXPECT_EQ(TypeName(*types, entry->type_index), std::optional<std::wstring>(L"Event"));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(HandlesTest, TheTableBufferGrowsFromOneByte) {
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(CreateEventExW(nullptr, nullptr, 0, kEventAccess));
    ASSERT_TRUE(event);
    const Result<SystemHandleList> list = QuerySystemHandles(1);
    ASSERT_TRUE(list);
    EXPECT_GT(list->buffer_bytes, 1U);
    EXPECT_NE(FindOwn(*list, event.get()), nullptr);
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(HandlesTest, TypeIndexesAreUniqueAndNameTheCommonTypes) {
  const HandleCountGuard guard;
  const Result<std::vector<ObjectType>> types = QueryObjectTypes();
  ASSERT_TRUE(types);
  std::vector<std::uint16_t> indexes;
  for (const ObjectType& type : *types) {
    indexes.push_back(type.index);
  }
  std::ranges::sort(indexes);
  EXPECT_EQ(std::ranges::adjacent_find(indexes), indexes.end());
  for (const wchar_t* name : {L"File", L"Key", L"Process", L"Thread", L"Token", L"Section"}) {
    EXPECT_NE(std::ranges::find(*types, std::wstring(name), &ObjectType::name), types->end())
        << name;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(HandlesTest, ANamedEventsNameAndAnUnnamedOnesEmptyName) {
  const std::wstring object = std::format(L"QInternalsHandlesTest-{}", GetCurrentProcessId());
  const HandleCountGuard guard;
  {
    const wil::unique_handle named(
        CreateEventExW(nullptr, (L"Local\\" + object).c_str(), 0, kEventAccess));
    const wil::unique_handle unnamed(CreateEventExW(nullptr, nullptr, 0, kEventAccess));
    ASSERT_TRUE(named && unnamed);
    const ProcessHandle self = ProcessHandle::Current();
    ObjectNameQuery query;
    EXPECT_EQ(query.Name().error().code(), static_cast<std::uint32_t>(ERROR_INVALID_STATE));

    const Result<DuplicatedHandle> named_copy =
        DuplicatedHandle::Duplicate(self, ValueOfHandle(named.get()), DuplicateAccess::kNone);
    ASSERT_TRUE(named_copy);
    query.Run(named_copy->get());
    const Result<std::wstring> name = query.Name();
    ASSERT_TRUE(name);
    EXPECT_TRUE(name->ends_with(L"\\BaseNamedObjects\\" + object)) << *name;

    const Result<DuplicatedHandle> unnamed_copy =
        DuplicatedHandle::Duplicate(self, ValueOfHandle(unnamed.get()), DuplicateAccess::kNone);
    ASSERT_TRUE(unnamed_copy);
    EXPECT_EQ(QueryObjectTypeName(unnamed_copy->get()), Result<std::wstring>(L"Event"));
    query.Run(unnamed_copy->get());
    EXPECT_EQ(query.Name(), Result<std::wstring>(L""));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(HandlesTest, AClosedHandleValueDoesNotDuplicate) {
  const HandleCountGuard guard;
  HANDLE closed = CreateEventExW(nullptr, nullptr, 0, kEventAccess);
  ASSERT_NE(closed, nullptr);
  ASSERT_NE(CloseHandle(closed), FALSE);
  const Result<DuplicatedHandle> copy = DuplicatedHandle::Duplicate(
      ProcessHandle::Current(), ValueOfHandle(closed), DuplicateAccess::kNone);
  ASSERT_FALSE(copy);
  EXPECT_EQ(copy.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_HANDLE));
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(HandlesTest, AKeysNameIsItsFullNtName) {
  const Result<UserSid> user = ProcessHandle::Current().User();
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
    const Result<DuplicatedHandle> copy = DuplicatedHandle::Duplicate(
        ProcessHandle::Current(), ValueOfHandle(key.get()), DuplicateAccess::kSame);
    ASSERT_TRUE(copy);
    const Result<std::wstring> name = QueryKeyName(copy->get());
    ASSERT_TRUE(name);
    EXPECT_TRUE(EqualsIgnoringCase(*name, L"\\REGISTRY\\USER\\" + user->text + L"\\Software"))
        << *name;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(HandlesTest, ProcessThreadAndTokenHandlesNameTheirTargets) {
  const Result<UserSid> user = ProcessHandle::Current().User();
  ASSERT_TRUE(user);
  const HandleCountGuard guard;
  {
    const wil::unique_handle process(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId()));
    const wil::unique_handle own_thread(
        OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId()));
    wil::unique_handle token;
    ASSERT_NE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()), FALSE);
    ASSERT_TRUE(process && own_thread);
    const ProcessHandle self = ProcessHandle::Current();

    const Result<DuplicatedHandle> process_copy = DuplicatedHandle::Duplicate(
        self, ValueOfHandle(process.get()), DuplicateAccess::kQueryProcess);
    ASSERT_TRUE(process_copy);
    EXPECT_EQ(ProcessIdOfHandle(process_copy->get()), Result<std::uint32_t>(GetCurrentProcessId()));

    const Result<DuplicatedHandle> thread_copy = DuplicatedHandle::Duplicate(
        self, ValueOfHandle(own_thread.get()), DuplicateAccess::kQueryThread);
    ASSERT_TRUE(thread_copy);
    const Result<ThreadIdentity> ids = ThreadIdentityOfHandle(thread_copy->get());
    ASSERT_TRUE(ids);
    EXPECT_EQ(ids->pid, GetCurrentProcessId());
    EXPECT_EQ(ids->tid, GetCurrentThreadId());

    const Result<DuplicatedHandle> token_copy =
        DuplicatedHandle::Duplicate(self, ValueOfHandle(token.get()), DuplicateAccess::kQueryToken);
    ASSERT_TRUE(token_copy);
    const Result<TokenIdentity> identity = TokenIdentityOfHandle(token_copy->get());
    ASSERT_TRUE(identity);
    EXPECT_EQ(identity->user, *user);
    EXPECT_NE(identity->logon_id, 0U);
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// The device of the named-pipe file system root and of NUL, read through a duplicate with no
// access, as NameResolver duplicates a file handle.
TEST(HandlesTest, DeviceNameQueryNamesTheDevice) {
  const HandleCountGuard guard;
  {
    const wil::unique_hfile pipes(CreateFileW(L"\\\\.\\pipe\\", GENERIC_READ,
                                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                              OPEN_EXISTING, 0, nullptr));
    const wil::unique_hfile null_device(CreateFileW(L"\\\\.\\NUL", GENERIC_READ,
                                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                                    OPEN_EXISTING, 0, nullptr));
    const wil::unique_handle event(CreateEventExW(nullptr, nullptr, 0, kEventAccess));
    ASSERT_TRUE(pipes && null_device && event);
    const ProcessHandle self = ProcessHandle::Current();
    DeviceNameQuery query;
    EXPECT_EQ(query.Name().error().code(), static_cast<std::uint32_t>(ERROR_INVALID_STATE));

    for (const auto& [file, device] : {std::pair{pipes.get(), L"\\Device\\NamedPipe"},
                                       std::pair{null_device.get(), L"\\Device\\Null"}}) {
      const Result<DuplicatedHandle> copy =
          DuplicatedHandle::Duplicate(self, ValueOfHandle(file), DuplicateAccess::kNone);
      ASSERT_TRUE(copy);
      ObjectNameQuery object_name;
      object_name.Run(copy->get());
      const Result<std::wstring> object = object_name.Name();
      // Shows whether NtQueryObject names the object on this build or the fallback applies.
      std::wcout << device << L": object name " << (object ? *object : object.error().ToString())
                 << L", refused by driver " << object_name.RefusedByDriver() << L'\n';
      query.Run(copy->get());
      EXPECT_EQ(query.Name(), Result<std::wstring>(device));
    }

    query.Run(event.get());
    EXPECT_FALSE(query.Name());
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

}  // namespace
}  // namespace qi::native
