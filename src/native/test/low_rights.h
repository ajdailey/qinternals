// What a program with a helper's token may do to this process, asked with that token on the calling
// thread.

#pragma once

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <set>
#include <string>

#include "low_token.h"
#include "qi/test_support/result_value.h"

namespace qi::native {

struct Right {
  const wchar_t* name;
  DWORD access;
};

inline constexpr std::array kProcessRights{
    Right{.name = L"terminate", .access = PROCESS_TERMINATE},
    Right{.name = L"VM read", .access = PROCESS_VM_READ},
    Right{.name = L"VM write", .access = PROCESS_VM_WRITE},
    Right{.name = L"VM operation", .access = PROCESS_VM_OPERATION},
    Right{.name = L"duplicate handle", .access = PROCESS_DUP_HANDLE},
    Right{.name = L"create thread", .access = PROCESS_CREATE_THREAD},
    Right{.name = L"create process", .access = PROCESS_CREATE_PROCESS},
    Right{.name = L"suspend", .access = PROCESS_SUSPEND_RESUME},
    Right{.name = L"set information", .access = PROCESS_SET_INFORMATION},
    Right{.name = L"query", .access = PROCESS_QUERY_INFORMATION},
    Right{.name = L"write DACL", .access = WRITE_DAC},
    Right{.name = L"write owner", .access = WRITE_OWNER},
    Right{.name = L"basic facts", .access = PROCESS_QUERY_LIMITED_INFORMATION},
    Right{.name = L"wait", .access = SYNCHRONIZE}};
inline constexpr std::array kThreadRights{
    Right{.name = L"thread terminate", .access = THREAD_TERMINATE},
    Right{.name = L"thread suspend", .access = THREAD_SUSPEND_RESUME},
    Right{.name = L"thread get context", .access = THREAD_GET_CONTEXT},
    Right{.name = L"thread set context", .access = THREAD_SET_CONTEXT},
    Right{.name = L"thread set token", .access = THREAD_SET_THREAD_TOKEN},
    Right{.name = L"thread impersonate", .access = THREAD_IMPERSONATE},
    Right{.name = L"thread basic facts", .access = THREAD_QUERY_LIMITED_INFORMATION},
    Right{.name = L"thread resume", .access = THREAD_RESUME},
    Right{.name = L"thread wait", .access = SYNCHRONIZE}};
inline constexpr std::array kTokenRights{
    Right{.name = L"token query", .access = TOKEN_QUERY},
    Right{.name = L"token duplicate", .access = TOKEN_DUPLICATE},
    Right{.name = L"token impersonate", .access = TOKEN_IMPERSONATE},
    Right{.name = L"token assign", .access = TOKEN_ASSIGN_PRIMARY},
    Right{.name = L"token adjust", .access = TOKEN_ADJUST_PRIVILEGES}};

// What the shield can leave open. A thread has a label and an access list of its own, which the
// shield does not change.
[[nodiscard]] inline std::set<std::wstring> ThreadBasics() {
  return {L"thread basic facts", L"thread resume", L"thread wait"};
}
// On an elevated process also what the programs of the desktop keep.
[[nodiscard]] inline std::set<std::wstring> ElevatedBasics() {
  std::set<std::wstring> basics = ThreadBasics();
  basics.insert({L"basic facts", L"wait"});
  return basics;
}

// The rights over this process, its calling thread and its token that opening them gives.
[[nodiscard]] inline std::set<std::wstring> RightsOfThisThread() {
  std::set<std::wstring> had;
  const auto note = [&had](const Right& right, bool opened) {
    if (opened) {
      had.insert(right.name);
    }
  };
  const auto process = [&note](const Right& right) {
    note(right,
         wil::unique_handle(OpenProcess(right.access, FALSE, GetCurrentProcessId())) != nullptr);
  };
  for (const Right& right : kProcessRights) {
    process(right);
  }
  for (const Right& right : kThreadRights) {
    note(right,
         wil::unique_handle(OpenThread(right.access, FALSE, GetCurrentThreadId())) != nullptr);
  }
  for (const Right& right : kTokenRights) {
    wil::unique_handle token;
    note(right, OpenProcessToken(GetCurrentProcess(), right.access, token.put()) != FALSE);
  }
  return had;
}

// Those a program with MakeLowToken's token has beyond `kept`.
[[nodiscard]] inline std::set<std::wstring> RightsOfAHelperBeyond(
    const std::set<std::wstring>& kept) {
  const auto low = test_support::ValueOf(MakeLowToken());
  if (!low || ImpersonateLoggedOnUser(low->get()) == FALSE) {
    ADD_FAILURE() << "no impersonation: " << GetLastError();
    return {L"unknown"};
  }
  const auto revert = wil::scope_exit([]() noexcept { static_cast<void>(RevertToSelf()); });
  // The control: the thread really runs at low integrity, so a refusal is the shield's.
  wil::unique_handle own;
  EXPECT_NE(OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, own.put()), FALSE);
  EXPECT_EQ(test_support::ValueOf(IntegrityOf(own.get())), DWORD{SECURITY_MANDATORY_LOW_RID});
  std::set<std::wstring> beyond = RightsOfThisThread();
  std::erase_if(beyond, [&kept](const std::wstring& right) { return kept.contains(right); });
  return beyond;
}

[[nodiscard]] inline std::size_t AllRights() {
  return kProcessRights.size() + kThreadRights.size() + kTokenRights.size();
}

}  // namespace qi::native
