#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/values.h"

namespace qi::native {

// Times are FILETIME units (100 ns); a create time counts from 1601-01-01 UTC.

// One entry of NtQuerySystemInformation(SystemProcessInformation). The fields winternl.h leaves
// reserved (create, user and kernel time, parent, page faults, private working set, I/O) come
// from the system_process layout row.
struct SystemProcessRecord {
  std::uint32_t pid = 0;
  std::uint32_t parent_pid = 0;  // InheritedFromUniqueProcessId: the creator's PID, maybe reused.
  std::uint64_t create_time = 0;
  std::wstring name;  // Empty for PID 0.
  std::uint32_t session_id = 0;
  std::uint32_t thread_count = 0;
  // Every thread waits, suspended; false without a thread. Read from the entry's thread records;
  // nullopt when they do not fit the entry or name another process.
  std::optional<bool> suspended;
  std::uint32_t handle_count = 0;
  std::int32_t base_priority = 0;
  std::uint64_t kernel_time = 0;
  std::uint64_t user_time = 0;
  std::uint64_t page_faults = 0;
  std::uint64_t working_set = 0;
  std::uint64_t peak_working_set = 0;
  std::uint64_t private_working_set = 0;
  std::uint64_t private_bytes = 0;  // PagefileUsage: commit charge, GetProcessMemoryInfo's.
  std::uint64_t virtual_size = 0;
  IoCounters io;
};

struct SystemProcessList {
  std::vector<SystemProcessRecord> records;  // In the order the system returned them.
  std::size_t buffer_bytes = 0;              // The buffer the successful call filled.
};

// The first buffer QuerySystemProcesses allocates.
inline constexpr std::size_t kDefaultProcessBuffer = std::size_t{512} << 10U;

// Every process, from one NtQuerySystemInformation(SystemProcessInformation) call whose buffer
// starts at `initial_buffer` bytes and grows on STATUS_INFO_LENGTH_MISMATCH. Fails with
// ERROR_NOT_SUPPORTED when no system_process layout row covers this build.
[[nodiscard]] Result<SystemProcessList> QuerySystemProcesses(
    std::size_t initial_buffer = kDefaultProcessBuffer);

// The counters of each logical processor in the calling thread's processor group: the system
// returns that group's processors only. Fails with ERROR_NOT_SUPPORTED when no layout row for
// the two classes covers this build.
[[nodiscard]] Result<std::vector<ProcessorCounters>> QueryProcessorCounters();

// System-wide I/O since boot (SystemPerformanceInformation). Fails with ERROR_NOT_SUPPORTED
// when no system_performance layout row covers this build.
[[nodiscard]] Result<IoCounters> QuerySystemIo();

// GetSystemTimes.
[[nodiscard]] Result<SystemTimes> QuerySystemTimes();

// GetPerformanceInfo.
[[nodiscard]] Result<PerformanceCounters> QueryPerformanceCounters();

// Logical processors in every processor group (GetActiveProcessorCount); at least 1.
[[nodiscard]] std::uint32_t LogicalProcessorCount() noexcept;

// One Toolhelp32 process entry (CreateToolhelp32Snapshot).
struct ToolhelpProcess {
  std::uint32_t pid = 0;
  std::uint32_t parent_pid = 0;
  std::uint32_t thread_count = 0;
  std::wstring exe_name;
};

[[nodiscard]] Result<std::vector<ToolhelpProcess>> ToolhelpProcesses();

// "DOMAIN\user" for `sid` (LookupAccountSidW). Fails with ERROR_INVALID_SID unless `sid` is
// exactly one valid SID. Can block on a domain controller: call it from a worker.
[[nodiscard]] Result<std::wstring> AccountNameOfSid(std::span<const std::byte> sid);

// GetProcessTimes.
struct ProcessTimes {
  std::uint64_t create = 0;
  std::uint64_t exit = 0;
  std::uint64_t kernel = 0;
  std::uint64_t user = 0;
};

// GetProcessMemoryInfo (PROCESS_MEMORY_COUNTERS_EX), in bytes.
struct ProcessMemory {
  std::uint64_t page_faults = 0;
  std::uint64_t working_set = 0;
  std::uint64_t peak_working_set = 0;
  std::uint64_t private_bytes = 0;  // PrivateUsage.
  std::uint64_t pagefile_usage = 0;
};

enum class ProcessAccess : std::uint8_t {
  kQueryLimited,           // PROCESS_QUERY_LIMITED_INFORMATION
  kQueryLimitedAndVmRead,  // Adds PROCESS_VM_READ, for reads of the process's memory.
  kDuplicateHandles,       // Adds PROCESS_DUP_HANDLE, for DuplicatedHandle (handles.h).
};

// A process handle (OpenProcess), closed on destruction.
class ProcessHandle {
 public:
  // Fails with OpenProcess's error: ERROR_ACCESS_DENIED for a process this token cannot open,
  // ERROR_INVALID_PARAMETER for a PID with no process (or PID 0).
  [[nodiscard]] static Result<ProcessHandle> Open(std::uint32_t pid, ProcessAccess access);
  // This process (GetCurrentProcess), never closed.
  [[nodiscard]] static ProcessHandle Current() noexcept;

  ProcessHandle(ProcessHandle&& other) noexcept;
  ProcessHandle& operator=(ProcessHandle&& other) noexcept;
  ProcessHandle(const ProcessHandle&) = delete;
  ProcessHandle& operator=(const ProcessHandle&) = delete;
  ~ProcessHandle();

  // The HANDLE, owned by this object; null after a move.
  [[nodiscard]] void* get() const noexcept { return handle_; }

  [[nodiscard]] Result<ProcessTimes> Times() const;
  [[nodiscard]] Result<ProcessMemory> Memory() const;
  [[nodiscard]] Result<std::uint32_t> HandleCount() const;
  [[nodiscard]] Result<IoCounters> Io() const;
  // QueryFullProcessImageNameW in Win32 form.
  [[nodiscard]] Result<std::wstring> ImagePath() const;
  // OpenProcessToken(TOKEN_QUERY), then TokenUser.
  [[nodiscard]] Result<UserSid> User() const;
  // IsProcessInJob: whether the process is in any job.
  [[nodiscard]] Result<bool> InJob() const;
  // GetPackageFullName; empty for a process without a package identity.
  [[nodiscard]] Result<std::wstring> PackageFullName() const;
  // GetProcessInformation(ProcessProtectionLevelInfo).
  [[nodiscard]] Result<ProtectionLevel> Protection() const;

 private:
  ProcessHandle(void* handle, bool owned) noexcept;

  void* handle_;  // Null after a move.
  bool owned_;
};

// QueryFullProcessImageNameW(PROCESS_NAME_NATIVE) on a HANDLE with
// PROCESS_QUERY_LIMITED_INFORMATION: the NT path of the file the kernel created the process from,
// as GetMappedFileNameW spells it ("\Device\HarddiskVolume3\a.exe").
[[nodiscard]] Result<std::wstring> QueryNtImagePath(void* process);

}  // namespace qi::native
