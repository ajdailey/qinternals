#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qi::native {

// Values the system queries in processes.h return, with no query of their own: the model
// libraries include this header and no other native header. Times are FILETIME units (100 ns).

// I/O operation counts and bytes since the process (or the system) started.
struct IoCounters {
  std::uint64_t read_operations = 0;
  std::uint64_t write_operations = 0;
  std::uint64_t other_operations = 0;
  std::uint64_t read_bytes = 0;
  std::uint64_t write_bytes = 0;
  std::uint64_t other_bytes = 0;

  friend bool operator==(const IoCounters&, const IoCounters&) = default;
};

// One logical processor's counters since boot (SystemProcessorPerformanceInformation, with
// SystemInterruptInformation for dpc_count). kernel includes idle, dpc and interrupt time, as
// the system reports it.
struct ProcessorCounters {
  std::uint64_t idle = 0;
  std::uint64_t kernel = 0;
  std::uint64_t user = 0;
  std::uint64_t dpc = 0;
  std::uint64_t interrupt = 0;
  std::uint64_t interrupt_count = 0;
  std::uint64_t dpc_count = 0;
};

// GetSystemTimes: kernel includes idle.
struct SystemTimes {
  std::uint64_t idle = 0;
  std::uint64_t kernel = 0;
  std::uint64_t user = 0;
};

// One physical disk's IOCTL_DISK_PERFORMANCE counters (DISK_PERFORMANCE), in 100 ns units.
struct DiskReading {
  std::wstring id;  // The disk's device interface path: the same disk while it stays attached.
  std::int64_t idle_time = 0;
  std::int64_t query_time = 0;  // When the system read the counters.

  friend bool operator==(const DiskReading&, const DiskReading&) = default;
};

// One row of GetIfTable2 (MIB_IF_ROW2). The table has a row per interface, filter layers included.
struct AdapterReading {
  std::uint64_t luid = 0;  // InterfaceLuid.
  std::uint64_t in_octets = 0;
  std::uint64_t out_octets = 0;
  std::uint32_t type = 0;  // The IANA ifType: 6 Ethernet, 24 software loopback, 71 802.11.
  bool up = false;         // OperStatus is IfOperStatusUp.
  bool connected = false;  // MediaConnectState is MediaConnectStateConnected.
  bool hardware = false;   // InterfaceAndOperStatusFlags.HardwareInterface.
  bool filter = false;     // InterfaceAndOperStatusFlags.FilterInterface.

  friend bool operator==(const AdapterReading&, const AdapterReading&) = default;
};

// GetPerformanceInfo, in bytes.
struct PerformanceCounters {
  std::uint64_t commit_total = 0;
  std::uint64_t commit_limit = 0;
  std::uint64_t commit_peak = 0;
  std::uint64_t physical_total = 0;
  std::uint64_t physical_available = 0;
  std::uint64_t system_cache = 0;
  std::uint64_t kernel_paged = 0;
  std::uint64_t kernel_nonpaged = 0;
  std::uint32_t handle_count = 0;
  std::uint32_t process_count = 0;
  std::uint32_t thread_count = 0;
};

// GetProcessInformation(ProcessProtectionLevelInfo): who signed the program, and so which
// protected processes may open it. The values are PROTECTION_LEVEL_* (winbase.h).
// Why the loader mapped a module (LDR_DLL_LOAD_REASON, read from its loader entry), mapped from
// the system's value in the native-access library; kUnknown for a value it does not know.
enum class LoadReason : std::uint8_t {
  kStaticDependency,
  kStaticForwarderDependency,
  kDynamicForwarderDependency,
  kDelayloadDependency,
  kDynamicLoad,
  kAsImageLoad,
  kAsDataLoad,
  kEnclavePrimary,
  kEnclaveDependency,
  kPatchImage,
  kUnknown,
};
inline constexpr std::size_t kLoadReasonCount = 11;

enum class ProtectionLevel : std::uint32_t {
  kWinTcbLight = 0,
  kWindows = 1,
  kWindowsLight = 2,
  kAntimalwareLight = 3,
  kLsaLight = 4,
  kWinTcb = 5,
  kCodeGenLight = 6,
  kAuthenticode = 7,
  kApp = 8,
  kNone = 0xFFFFFFFE,
};

// Where a signature check looks for revocation data.
enum class RevocationMode : std::uint8_t {
  kOnline,     // The certificates' servers, where the cache has no answer. Waits for them.
  kCacheOnly,  // The data Windows has cached: no network request.
};

// A token user SID: its binary form and its S-1-... string.
struct UserSid {
  std::vector<std::byte> binary;
  std::wstring text;

  friend bool operator==(const UserSid&, const UserSid&) = default;
};

}  // namespace qi::native
