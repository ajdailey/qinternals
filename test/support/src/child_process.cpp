#include "qi/test_support/child_process.h"

#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <expected>
#include <format>
#include <vector>

namespace qi::test_support {
namespace {

constexpr std::size_t kInitialPathLength = 260;
constexpr DWORD kPollMilliseconds = 10;
constexpr DWORD kEndMilliseconds = 10000;  // For a terminated child to end.

// This executable's full path (GetModuleFileNameW, any length).
[[nodiscard]] Result<std::wstring> ThisExecutable() {
  std::wstring path(kInitialPathLength, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) {
      return std::unexpected(Error::Win32(GetLastError(), L"GetModuleFileNameW"));
    }
    if (length < path.size()) {
      path.resize(length);
      return path;
    }
    path.resize(path.size() * 2);
  }
}

// Appends what the pipe holds now; false once the pipe is broken (every write end closed).
[[nodiscard]] Result<bool> ReadAvailable(HANDLE pipe, std::string& output) {
  DWORD available = 0;
  if (PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) == 0) {
    const DWORD error = GetLastError();
    if (error == ERROR_BROKEN_PIPE) {
      return false;
    }
    return std::unexpected(Error::Win32(error, L"PeekNamedPipe"));
  }
  if (available == 0) {
    return true;
  }
  std::vector<char> buffer(available);
  DWORD read = 0;
  if (ReadFile(pipe, buffer.data(), available, &read, nullptr) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"ReadFile(pipe)"));
  }
  output.append(buffer.data(), read);
  return true;
}

}  // namespace

std::wstring DisabledTestArguments(std::wstring_view suite, std::wstring_view name) {
  return std::format(L"--gtest_filter={}.DISABLED_{} --gtest_also_run_disabled_tests", suite, name);
}

Result<ChildOutcome> RunThisExecutable(std::wstring_view arguments,
                                       std::chrono::milliseconds bound) {
  const Result<std::wstring> image = ThisExecutable();
  if (!image) {
    return std::unexpected(image.error());
  }
  return RunExecutable(*image, arguments, bound);
}

Result<ChildOutcome> RunExecutable(const std::wstring& image, std::wstring_view arguments,
                                   std::chrono::milliseconds bound) {
  wil::unique_handle read_end;
  wil::unique_handle write_end;
  if (CreatePipe(&read_end, &write_end, nullptr, 0) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"CreatePipe"));
  }
  if (SetHandleInformation(write_end.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"SetHandleInformation"));
  }
  SIZE_T list_size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &list_size);
  const wil::unique_process_heap list_memory(HeapAlloc(GetProcessHeap(), 0, list_size));
  auto* list = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list_memory.get());
  // On the pointer itself: /analyze does not carry the owner's check across the cast.
  if (list == nullptr) {
    return std::unexpected(Error::Win32(ERROR_NOT_ENOUGH_MEMORY, L"HeapAlloc"));
  }
  if (InitializeProcThreadAttributeList(list, 1, 0, &list_size) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"InitializeProcThreadAttributeList"));
  }
  const auto delete_list = wil::scope_exit([list] { DeleteProcThreadAttributeList(list); });
  std::array<HANDLE, 1> inherited = {write_end.get()};
  if (UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                static_cast<void*>(inherited.data()), sizeof(inherited), nullptr,
                                nullptr) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"UpdateProcThreadAttribute"));
  }
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdOutput = write_end.get();
  startup.StartupInfo.hStdError = write_end.get();
  startup.lpAttributeList = list;
  std::wstring command_line = std::format(L"\"{}\" {}", image, arguments);
  wil::unique_process_information process;
  if (CreateProcessW(image.c_str(), command_line.data(), nullptr, nullptr, TRUE,
                     CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                     &startup.StartupInfo, &process) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"CreateProcessW"));
  }
  write_end.reset();  // The child's copy is now the only write end.

  ChildOutcome outcome;
  const auto deadline = std::chrono::steady_clock::now() + bound;
  for (;;) {
    const Result<bool> open = ReadAvailable(read_end.get(), outcome.output);
    if (!open) {
      return std::unexpected(open.error());
    }
    if (!*open) {
      break;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      TerminateProcess(process.hProcess, ERROR_TIMEOUT);
      // Its files are free once it has ended.
      WaitForSingleObject(process.hProcess, kEndMilliseconds);
      return std::unexpected(Error::Win32(ERROR_TIMEOUT, std::format(L"child {}", arguments)));
    }
    // Wakes when the child ends; output written meanwhile is read on the next pass.
    WaitForSingleObject(process.hProcess, kPollMilliseconds);
  }
  if (WaitForSingleObject(process.hProcess, static_cast<DWORD>(bound.count())) != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    WaitForSingleObject(process.hProcess, kEndMilliseconds);
    return std::unexpected(Error::Win32(ERROR_TIMEOUT, std::format(L"child {} exit", arguments)));
  }
  outcome.ended = std::chrono::steady_clock::now();
  DWORD exit_code = 0;
  GetExitCodeProcess(process.hProcess, &exit_code);
  outcome.exit_code = exit_code;
  return outcome;
}

}  // namespace qi::test_support
