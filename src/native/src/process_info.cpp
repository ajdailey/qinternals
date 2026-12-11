#include "process_info.h"

// winternl.h needs windows.h first.
#include <winternl.h>

#include <bit>
#include <cstddef>
#include <expected>

#include "nt/ntdll.h"

namespace qi::native {
namespace {

// The first GetModuleFileNameW buffer, in characters; the buffer doubles until the path fits.
constexpr std::size_t kInitialPathChars = 260;
// A path longer than the longest NT path (32,767 characters) is an error.
constexpr std::size_t kMaxPathChars = 32768;

}  // namespace

Result<std::uint64_t> QueryPebAddress(HANDLE process, layouts::ProcessWidth width) {
  const nt::NtQueryInformationProcessFn query = nt::Ntdll().query_information_process;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll!NtQueryInformationProcess"));
  }
  if (width == layouts::ProcessWidth::k64) {
    PROCESS_BASIC_INFORMATION basic{};
    const NTSTATUS status =
        query(process, nt::kProcessBasicInformation, &basic, sizeof(basic), nullptr);
    if (status < 0) {
      return std::unexpected(
          Error::NtStatus(status, L"NtQueryInformationProcess(ProcessBasicInformation)"));
    }
    return std::bit_cast<std::uintptr_t>(basic.PebBaseAddress);
  }
  ULONG_PTR peb32 = 0;
  const NTSTATUS status =
      query(process, nt::kProcessWow64Information, &peb32, sizeof(peb32), nullptr);
  if (status < 0) {
    return std::unexpected(
        Error::NtStatus(status, L"NtQueryInformationProcess(ProcessWow64Information)"));
  }
  return peb32;
}

Result<std::wstring> ModuleFileName(HMODULE module) {
  std::wstring path(kInitialPathChars, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, L"GetModuleFileNameW"));
    }
    if (length < path.size()) {
      path.resize(length);
      return path;
    }
    if (path.size() >= kMaxPathChars) {
      return std::unexpected(Error::Win32(ERROR_INSUFFICIENT_BUFFER, L"GetModuleFileNameW"));
    }
    path.assign(path.size() * 2, L'\0');
  }
}

std::wstring_view FileNamePart(std::wstring_view path) noexcept {
  const std::size_t slash = path.find_last_of(L'\\');
  return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
}

}  // namespace qi::native
