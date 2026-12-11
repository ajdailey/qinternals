// The documented process and system calls behind processes.h.

#include "qi/native/processes.h"

#include <wil/resource.h>
#include <windows.h>
// appmodel.h, psapi.h, sddl.h and tlhelp32.h need windows.h first.
#include <appmodel.h>
#include <psapi.h>
#include <sddl.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace qi::native {
namespace {

constexpr unsigned kHighShift = 32;
constexpr DWORD kFirstPathChars = 260;
constexpr DWORD kMaxPathChars = 32768;

[[nodiscard]] std::uint64_t Ticks(const FILETIME& time) noexcept {
  return (std::uint64_t{time.dwHighDateTime} << kHighShift) | time.dwLowDateTime;
}

[[nodiscard]] Error LastError(std::wstring operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, std::move(operation));
}

[[nodiscard]] DWORD AccessMask(ProcessAccess access) noexcept {
  return access == ProcessAccess::kQueryLimitedAndVmRead
             ? PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ
             : PROCESS_QUERY_LIMITED_INFORMATION;
}

}  // namespace

Result<SystemTimes> QuerySystemTimes() {
  FILETIME idle{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetSystemTimes(&idle, &kernel, &user) == FALSE) {
    return std::unexpected(LastError(L"GetSystemTimes"));
  }
  return SystemTimes{.idle = Ticks(idle), .kernel = Ticks(kernel), .user = Ticks(user)};
}

Result<PerformanceCounters> QueryPerformanceCounters() {
  PERFORMANCE_INFORMATION info{};
  info.cb = sizeof(info);
  if (K32GetPerformanceInfo(&info, sizeof(info)) == FALSE) {
    return std::unexpected(LastError(L"GetPerformanceInfo"));
  }
  const std::uint64_t page = info.PageSize;
  return PerformanceCounters{
      .commit_total = info.CommitTotal * page,
      .commit_limit = info.CommitLimit * page,
      .commit_peak = info.CommitPeak * page,
      .physical_total = info.PhysicalTotal * page,
      .physical_available = info.PhysicalAvailable * page,
      .system_cache = info.SystemCache * page,
      .kernel_paged = info.KernelPaged * page,
      .kernel_nonpaged = info.KernelNonpaged * page,
      .handle_count = info.HandleCount,
      .process_count = info.ProcessCount,
      .thread_count = info.ThreadCount,
  };
}

std::uint32_t LogicalProcessorCount() noexcept {
  const DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  return count == 0 ? 1 : count;
}

Result<std::vector<ToolhelpProcess>> ToolhelpProcesses() {
  const wil::unique_tool_help_snapshot snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snapshot) {
    return std::unexpected(LastError(L"CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS)"));
  }
  std::vector<ToolhelpProcess> processes;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (Process32FirstW(snapshot.get(), &entry) == FALSE) {
    return std::unexpected(LastError(L"Process32FirstW"));
  }
  for (bool more = true; more; more = Process32NextW(snapshot.get(), &entry) != FALSE) {
    const std::span<const wchar_t> exe(entry.szExeFile);
    processes.push_back(ToolhelpProcess{
        .pid = entry.th32ProcessID,
        .parent_pid = entry.th32ParentProcessID,
        .thread_count = entry.cntThreads,
        .exe_name = std::wstring(exe.begin(), std::ranges::find(exe, L'\0')),
    });
  }
  const DWORD error = GetLastError();
  if (error != ERROR_NO_MORE_FILES) {
    return std::unexpected(Error::Win32(error, L"Process32NextW"));
  }
  return processes;
}

Result<std::wstring> AccountNameOfSid(std::span<const std::byte> sid) {
  // IsValidSid reads the 8-byte header and checks the sub-authority count, not the buffer: the
  // span must hold the header and exactly the length GetLengthSid gives.
  constexpr std::size_t kSidHeader = 8;
  std::vector<std::byte> copy(sid.begin(), sid.end());
  PSID const binary = copy.data();
  if (copy.size() < kSidHeader || IsValidSid(binary) == FALSE ||
      GetLengthSid(binary) != copy.size()) {
    return std::unexpected(Error::Win32(ERROR_INVALID_SID, L"LookupAccountSidW"));
  }
  DWORD name_chars = 0;
  DWORD domain_chars = 0;
  SID_NAME_USE use = SidTypeUnknown;
  static_cast<void>(
      LookupAccountSidW(nullptr, binary, nullptr, &name_chars, nullptr, &domain_chars, &use));
  const DWORD sizing = GetLastError();
  if (sizing != ERROR_INSUFFICIENT_BUFFER) {
    return std::unexpected(Error::Win32(sizing, L"LookupAccountSidW"));
  }
  std::wstring name(name_chars, L'\0');
  std::wstring domain(domain_chars, L'\0');
  if (LookupAccountSidW(nullptr, binary, name.data(), &name_chars, domain.data(), &domain_chars,
                        &use) == FALSE) {
    return std::unexpected(LastError(L"LookupAccountSidW"));
  }
  name.resize(name_chars);
  domain.resize(domain_chars);
  return domain.empty() ? name : domain + L"\\" + name;
}

ProcessHandle::ProcessHandle(void* handle, bool owned) noexcept : handle_(handle), owned_(owned) {}

Result<ProcessHandle> ProcessHandle::Open(std::uint32_t pid, ProcessAccess access) {
  HANDLE const handle = OpenProcess(AccessMask(access), FALSE, pid);
  if (handle == nullptr) {
    return std::unexpected(LastError(std::format(L"OpenProcess({})", pid)));
  }
  return ProcessHandle(handle, true);
}

ProcessHandle ProcessHandle::Current() noexcept { return {GetCurrentProcess(), false}; }

ProcessHandle::ProcessHandle(ProcessHandle&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)), owned_(std::exchange(other.owned_, false)) {}

ProcessHandle& ProcessHandle::operator=(ProcessHandle&& other) noexcept {
  if (this != &other) {
    if (owned_ && handle_ != nullptr) {
      static_cast<void>(CloseHandle(handle_));
    }
    handle_ = std::exchange(other.handle_, nullptr);
    owned_ = std::exchange(other.owned_, false);
  }
  return *this;
}

ProcessHandle::~ProcessHandle() {
  if (owned_ && handle_ != nullptr) {
    static_cast<void>(CloseHandle(handle_));
  }
}

Result<ProcessTimes> ProcessHandle::Times() const {
  FILETIME create{};
  FILETIME exit{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(handle_, &create, &exit, &kernel, &user) == FALSE) {
    return std::unexpected(LastError(L"GetProcessTimes"));
  }
  return ProcessTimes{
      .create = Ticks(create), .exit = Ticks(exit), .kernel = Ticks(kernel), .user = Ticks(user)};
}

Result<ProcessMemory> ProcessHandle::Memory() const {
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  // PROCESS_MEMORY_COUNTERS_EX starts with PROCESS_MEMORY_COUNTERS; the call takes the base type.
  if (K32GetProcessMemoryInfo(handle_, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                              sizeof(counters)) == FALSE) {
    return std::unexpected(LastError(L"GetProcessMemoryInfo"));
  }
  return ProcessMemory{.page_faults = counters.PageFaultCount,
                       .working_set = counters.WorkingSetSize,
                       .peak_working_set = counters.PeakWorkingSetSize,
                       .private_bytes = counters.PrivateUsage,
                       .pagefile_usage = counters.PagefileUsage};
}

Result<std::uint32_t> ProcessHandle::HandleCount() const {
  DWORD count = 0;
  if (GetProcessHandleCount(handle_, &count) == FALSE) {
    return std::unexpected(LastError(L"GetProcessHandleCount"));
  }
  return count;
}

Result<IoCounters> ProcessHandle::Io() const {
  IO_COUNTERS counters{};
  if (GetProcessIoCounters(handle_, &counters) == FALSE) {
    return std::unexpected(LastError(L"GetProcessIoCounters"));
  }
  return IoCounters{.read_operations = counters.ReadOperationCount,
                    .write_operations = counters.WriteOperationCount,
                    .other_operations = counters.OtherOperationCount,
                    .read_bytes = counters.ReadTransferCount,
                    .write_bytes = counters.WriteTransferCount,
                    .other_bytes = counters.OtherTransferCount};
}

Result<std::wstring> ProcessHandle::ImagePath() const {
  std::wstring path(kFirstPathChars, L'\0');
  for (;;) {
    auto size = static_cast<DWORD>(path.size());
    if (QueryFullProcessImageNameW(handle_, 0, path.data(), &size) != FALSE) {
      path.resize(size);
      return path;
    }
    const DWORD error = GetLastError();
    if (error != ERROR_INSUFFICIENT_BUFFER || path.size() >= kMaxPathChars) {
      return std::unexpected(Error::Win32(error, L"QueryFullProcessImageNameW"));
    }
    path.assign(path.size() * 2, L'\0');
  }
}

Result<UserSid> ProcessHandle::User() const {
  wil::unique_handle token;
  if (OpenProcessToken(handle_, TOKEN_QUERY, token.put()) == FALSE) {
    return std::unexpected(LastError(L"OpenProcessToken(TOKEN_QUERY)"));
  }
  DWORD size = 0;
  static_cast<void>(GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size));
  const DWORD sizing = GetLastError();
  if (sizing != ERROR_INSUFFICIENT_BUFFER || size < sizeof(TOKEN_USER)) {
    return std::unexpected(Error::Win32(sizing, L"GetTokenInformation(TokenUser)"));
  }
  // TOKEN_USER holds a pointer: the buffer is pointer-aligned.
  std::vector<void*> buffer((size + sizeof(void*) - 1) / sizeof(void*));
  if (GetTokenInformation(token.get(), TokenUser, static_cast<void*>(buffer.data()), size, &size) ==
      FALSE) {
    return std::unexpected(LastError(L"GetTokenInformation(TokenUser)"));
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
  PSID const sid = user->User.Sid;
  if (sid == nullptr || IsValidSid(sid) == FALSE) {
    return std::unexpected(Error::Win32(ERROR_INVALID_SID, L"GetTokenInformation(TokenUser)"));
  }
  const DWORD length = GetLengthSid(sid);
  UserSid result;
  result.binary.resize(length);
  std::memcpy(result.binary.data(), sid, length);
  wil::unique_hlocal_string text;
  if (ConvertSidToStringSidW(sid, text.put()) == FALSE) {
    return std::unexpected(LastError(L"ConvertSidToStringSidW"));
  }
  result.text = text.get();
  return result;
}

Result<bool> ProcessHandle::InJob() const {
  BOOL in_job = FALSE;
  if (IsProcessInJob(handle_, nullptr, &in_job) == FALSE) {
    return std::unexpected(LastError(L"IsProcessInJob"));
  }
  return in_job != FALSE;
}

Result<std::wstring> ProcessHandle::PackageFullName() const {
  std::wstring name(PACKAGE_FULL_NAME_MAX_LENGTH + 1, L'\0');
  auto length = static_cast<UINT32>(name.size());
  const LONG status = GetPackageFullName(handle_, &length, name.data());
  if (status == APPMODEL_ERROR_NO_PACKAGE) {
    return std::wstring();
  }
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(static_cast<DWORD>(status), L"GetPackageFullName"));
  }
  name.resize(length == 0 ? 0 : length - 1);  // `length` counts the terminator.
  return name;
}

Result<ProtectionLevel> ProcessHandle::Protection() const {
  static_assert(static_cast<DWORD>(ProtectionLevel::kApp) == PROTECTION_LEVEL_PPL_APP);
  static_assert(static_cast<DWORD>(ProtectionLevel::kNone) == PROTECTION_LEVEL_NONE);
  PROCESS_PROTECTION_LEVEL_INFORMATION info{};
  if (GetProcessInformation(handle_, ProcessProtectionLevelInfo, &info, sizeof(info)) == FALSE) {
    return std::unexpected(LastError(L"GetProcessInformation(ProcessProtectionLevelInfo)"));
  }
  return static_cast<ProtectionLevel>(info.ProtectionLevel);
}

}  // namespace qi::native
