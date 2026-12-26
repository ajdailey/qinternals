#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/processes.h"
#include "qi/native/system_calls.h"
#include "qi/native/values.h"

namespace qi::native {

// Where a loader list read ends.
enum class LoaderListEnd : std::uint8_t {
  kComplete,  // Back at the list head.
  kTooLong,   // kMaxLoaderEntries entries, or 8 MiB of names, without reaching the head.
  kCycle,     // A link back to an entry already read.
  kChanged,   // The list changed during the read, also on the one retry.
};

// Entries a loader list read decodes before it stops with kTooLong.
inline constexpr std::size_t kMaxLoaderEntries = 16384;

// One entry of a process's InLoadOrderModuleList.
struct LoaderModule {
  std::uint64_t base = 0;  // DllBase.
  std::uint32_t size = 0;  // SizeOfImage.
  std::wstring path;       // FullDllName, as the loader wrote it.
  std::wstring name;       // BaseDllName.
  std::uint32_t load_count = 0;
  LoadReason load_reason = LoadReason::kUnknown;
  std::uint64_t load_time = 0;  // FILETIME units.
};

struct LoaderModuleList {
  std::vector<LoaderModule> modules;  // In load order, up to where the read ended.
  LoaderListEnd end = LoaderListEnd::kComplete;
};

// The loader lists of one process: the native PEB's, and the PEB32's of a WOW64 process.
struct LoaderLists {
  Result<LoaderModuleList> native;
  std::optional<Result<LoaderModuleList>> wow64;  // nullopt: not a WOW64 process.
  std::optional<std::uint64_t> image_base{};      // QueryImageBase; nullopt when it fails.
};

// Reads the loader lists through the PEB loader layout rows (the WOW64 row checked against a child
// on its first use on an unverified build: blocks for up to 15 s). A list that changes during the
// read is read once more. A list fails with ERROR_NOT_SUPPORTED where no row covers the build.
// A `stop` during that check ends it, and the WOW64 list fails with ERROR_CANCELLED; the next read
// checks again. The process can hold a read of its memory up: `calls` makes each. `process` needs
// PROCESS_QUERY_LIMITED_INFORMATION and PROCESS_VM_READ. Call it from a worker.
[[nodiscard]] LoaderLists ReadLoaderLists(const ProcessHandle& process, const SystemCalls& calls,
                                          const std::stop_token& stop = {});

enum class RegionKind : std::uint8_t { kImage, kMapped };  // MEM_IMAGE, MEM_MAPPED.

// One image or mapped-view allocation of a process.
struct MappedRegion {
  std::uint64_t base = 0;  // AllocationBase.
  std::uint64_t size = 0;  // Every region of the allocation, reserved ones included.
  RegionKind kind = RegionKind::kImage;
  // GetMappedFileNameW: the NT device path. Empty for a view of a pagefile-backed section, or
  // when the call fails.
  std::wstring nt_name;
};

// What a region walk keeps of one process. A browser has some 5,000 allocations with 1 MiB of
// names.
inline constexpr std::size_t kMostRegions = std::size_t{1} << 18U;
inline constexpr std::size_t kMostRegionNameBytes = std::size_t{64} << 20U;
struct RegionLimits {
  std::size_t regions = kMostRegions;
  std::size_t name_bytes = kMostRegionNameBytes;
};

struct MappedRegionList {
  std::vector<MappedRegion> regions;  // In address order.
  // A limit was reached: later regions are missing, or have no name.
  bool cut = false;
};

// GetMappedFileNameW at `base` of `process` (a process HANDLE with
// PROCESS_QUERY_LIMITED_INFORMATION): the NT device path of the file mapped there now. Fails with
// ERROR_FILE_NOT_FOUND when no file is.
[[nodiscard]] Result<std::wstring> QueryMappedFileName(void* process, std::uint64_t base);

// Each image and mapped allocation of `process` (a process HANDLE, such as ProcessHandle::get()),
// in address order. `process` needs PROCESS_QUERY_LIMITED_INFORMATION only, so a protected process
// other than System is read, up to `limits`. Fails with VirtualQueryEx's error at address 0 (System
// refuses), or ERROR_CANCELLED once `stop` is requested.
[[nodiscard]] Result<MappedRegionList> ReadMappedRegions(void* process, const std::stop_token& stop,
                                                         const RegionLimits& limits = {});

// Whether the image mapped at `base` is mapped not executable: an image loaded as a resource
// (NtQueryVirtualMemory(MemoryImageInformation), ImageNotExecutable). `process` needs
// PROCESS_QUERY_LIMITED_INFORMATION (a HANDLE, as ReadMappedRegions).
[[nodiscard]] Result<bool> QueryImageNotExecutable(void* process, std::uint64_t base);

// One loaded kernel driver.
struct KernelDriver {
  std::uint64_t base = 0;  // 0 where the system withholds this one address.
  // GetDeviceDriverFileNameW, as the system names it (\SystemRoot\..., \??\C:\...); empty for a
  // base of 0, or when the call fails.
  std::wstring path;
};

inline constexpr std::uint32_t kErrorPrivilegeNotHeld = 1314;  // ERROR_PRIVILEGE_NOT_HELD

// EnumDeviceDrivers, then GetDeviceDriverFileNameW for each nonzero base. Fails with
// ERROR_PRIVILEGE_NOT_HELD when every base is 0: the system withholds kernel addresses (every
// base 0 under a UAC limited token on 26300, 242 of 242), and no driver can be named.
[[nodiscard]] Result<std::vector<KernelDriver>> ReadKernelDrivers();

}  // namespace qi::native
