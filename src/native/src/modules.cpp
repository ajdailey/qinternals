#include "qi/native/modules.h"

#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "layouts/layout_readers.h"
#include "layouts/peb_loader.h"
#include "layouts/wow64_check.h"
#include "nt/ntdll.h"
#include "process_info.h"
#include "qi/native/process_image.h"
#include "qi/native/windows_build.h"
#include "remote_memory.h"

namespace qi::native {
namespace {

using layouts::ProcessWidth;

constexpr DWORD kInitialNameChars = 512;
constexpr DWORD kMaxNameChars = 32768;
constexpr std::size_t kStopInterval = 256;
constexpr std::size_t kInitialDrivers = 512;

[[nodiscard]] Error LastError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error, operation);
}

// LDR_DLL_LOAD_REASON 0 to 9 (phnt); -1 (LoadReasonUnknown) and any other value are kUnknown.
[[nodiscard]] LoadReason ReasonOf(std::uint32_t value) noexcept {
  constexpr std::uint32_t kLastKnown = 9;
  return value <= kLastKnown ? static_cast<LoadReason>(value) : LoadReason::kUnknown;
}

[[nodiscard]] LoaderListEnd EndOf(layouts::LoaderWalkEnd end) noexcept {
  switch (end) {
    case layouts::LoaderWalkEnd::kComplete:
    case layouts::LoaderWalkEnd::kStopped:
      return LoaderListEnd::kComplete;
    case layouts::LoaderWalkEnd::kTooLong:
      return LoaderListEnd::kTooLong;
    case layouts::LoaderWalkEnd::kCycle:
      return LoaderListEnd::kCycle;
    case layouts::LoaderWalkEnd::kChanged:
      return LoaderListEnd::kChanged;
  }
  return LoaderListEnd::kChanged;
}

// One list read through `offsets`, read once more when it changed during the walk.
[[nodiscard]] Result<LoaderModuleList> ReadList(HANDLE process,
                                                const layouts::PebLoaderOffsets& offsets,
                                                ProcessWidth width, const SystemCalls& calls) {
  Result<std::uint64_t> peb = layouts::PebOfWidth(process, width);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  const ProcessRemoteMemory memory(process, calls);
  constexpr layouts::LoaderLimits kLimits{.links = kMaxLoaderEntries};
  Result<layouts::LoaderList> list = layouts::ReadLoaderList(memory, *peb, offsets, width, kLimits);
  if (list && list->end == layouts::LoaderWalkEnd::kChanged) {
    list = layouts::LoaderList();  // Freed before the second is read.
    list = layouts::ReadLoaderList(memory, *peb, offsets, width, kLimits);
  }
  if (!list) {
    return std::unexpected(list.error());
  }
  LoaderModuleList result{.modules = {}, .end = EndOf(list->end)};
  result.modules.reserve(list->entries.size());
  for (layouts::LoaderEntry& entry : list->entries) {
    result.modules.push_back(LoaderModule{.base = entry.dll_base,
                                          .size = entry.size_of_image,
                                          .path = std::move(entry.full_name),
                                          .name = std::move(entry.base_name),
                                          .load_count = entry.load_count,
                                          .load_reason = ReasonOf(entry.load_reason),
                                          .load_time = entry.load_time});
  }
  return result;
}

[[nodiscard]] Error NoRow(std::uint32_t build) {
  return Error::Win32(ERROR_NOT_SUPPORTED,
                      std::format(L"no PEB loader layout row for build {}", build));
}

[[nodiscard]] std::wstring MappedFileName(HANDLE process, std::uint64_t base) {
  auto* const address = std::bit_cast<void*>(static_cast<std::uintptr_t>(base));
  for (DWORD size = kInitialNameChars; size <= kMaxNameChars; size *= 2) {
    std::wstring name(size, L'\0');
    const DWORD length = K32GetMappedFileNameW(process, address, name.data(), size);
    if (length == 0) {
      return {};
    }
    // A name that fills the buffer may be cut.
    if (length < size - 1) {
      name.resize(length);
      return name;
    }
  }
  return {};
}

}  // namespace

Result<std::wstring> QueryMappedFileName(void* process, std::uint64_t base) {
  std::wstring name = MappedFileName(static_cast<HANDLE>(process), base);
  if (name.empty()) {
    return std::unexpected(Error::Win32(
        ERROR_FILE_NOT_FOUND, std::format(L"GetMappedFileNameW(0x{:X}): no file mapped", base)));
  }
  return name;
}

LoaderLists ReadLoaderLists(const ProcessHandle& process, const SystemCalls& calls,
                            const std::stop_token& stop) {
  auto* const handle = static_cast<HANDLE>(process.get());
  LoaderLists lists;
  const Result<WindowsBuild> build = QueryWindowsBuild();
  if (!build) {
    lists.native = std::unexpected(build.error());
    return lists;
  }
  const auto* row = layouts::FindRow(layouts::PebLoaderRows(), build->build, ProcessWidth::k64);
  lists.native = row != nullptr ? ReadList(handle, row->offsets, ProcessWidth::k64, calls)
                                : Result<LoaderModuleList>(std::unexpected(NoRow(build->build)));
  if (const Result<std::uint64_t> base = QueryImageBase(handle, calls)) {
    lists.image_base = *base;
  }
  const Result<std::uint64_t> peb32 = QueryPebAddress(handle, ProcessWidth::kWow64);
  if (peb32 && *peb32 == 0) {
    return lists;
  }
  if (!peb32) {
    lists.wow64 = std::unexpected(peb32.error());
    return lists;
  }
  const Result<layouts::Wow64Rows> rows = layouts::CheckedWow64Rows(build->build, stop);
  lists.wow64 = rows ? ReadList(handle, rows->loader->offsets, ProcessWidth::kWow64, calls)
                     : Result<LoaderModuleList>(std::unexpected(rows.error()));
  return lists;
}

Result<MappedRegionList> ReadMappedRegions(void* process, const std::stop_token& stop,
                                           const RegionLimits& limits) {
  auto* const handle = static_cast<HANDLE>(process);
  MappedRegionList list;
  std::vector<MappedRegion>& regions = list.regions;
  std::uint64_t address = 0;
  for (std::size_t count = 0;; ++count) {
    if (count % kStopInterval == kStopInterval - 1 && stop.stop_requested()) {
      return std::unexpected(Error::Win32(ERROR_CANCELLED, L"region walk canceled"));
    }
    MEMORY_BASIC_INFORMATION info{};
    const void* const at = std::bit_cast<const void*>(static_cast<std::uintptr_t>(address));
    if (VirtualQueryEx(handle, at, &info, sizeof(info)) == 0) {
      // ERROR_INVALID_PARAMETER past the highest user address ends the walk.
      if (count > 0 && GetLastError() == ERROR_INVALID_PARAMETER) {
        break;
      }
      return std::unexpected(LastError(std::format(L"VirtualQueryEx(0x{:X})", address)));
    }
    const auto base = static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(info.BaseAddress));
    const auto allocation =
        static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(info.AllocationBase));
    if (info.State != MEM_FREE && (info.Type == MEM_IMAGE || info.Type == MEM_MAPPED)) {
      if (!regions.empty() && regions.back().base == allocation) {
        regions.back().size += info.RegionSize;
      } else if (regions.size() >= limits.regions) {
        list.cut = true;
        break;
      } else {
        regions.push_back(
            MappedRegion{.base = allocation,
                         .size = info.RegionSize,
                         .kind = info.Type == MEM_IMAGE ? RegionKind::kImage : RegionKind::kMapped,
                         .nt_name = {}});
      }
    }
    const std::uint64_t next = base + info.RegionSize;
    if (next <= address) {
      break;
    }
    address = next;
  }
  std::size_t name_bytes = 0;
  for (MappedRegion& region : regions) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(ERROR_CANCELLED, L"region walk canceled"));
    }
    std::wstring name = MappedFileName(handle, region.base);
    name_bytes += name.size() * sizeof(wchar_t);
    if (name_bytes > limits.name_bytes) {
      list.cut = true;
      break;
    }
    region.nt_name = std::move(name);
  }
  return list;
}

Result<bool> QueryImageNotExecutable(void* process, std::uint64_t base) {
  const nt::NtQueryVirtualMemoryFn query = nt::Ntdll().query_virtual_memory;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll!NtQueryVirtualMemory"));
  }
  nt::MemoryImageInformation information{};
  const NTSTATUS status =
      query(static_cast<HANDLE>(process), std::bit_cast<void*>(static_cast<std::uintptr_t>(base)),
            nt::kMemoryImageInformation, &information, sizeof(information), nullptr);
  if (status < 0) {
    return std::unexpected(Error::NtStatus(
        status, std::format(L"NtQueryVirtualMemory(MemoryImageInformation, 0x{:X})", base)));
  }
  return (information.image_flags & nt::kImageNotExecutable) != 0;
}

Result<std::vector<KernelDriver>> ReadKernelDrivers() {
  std::vector<void*> bases(kInitialDrivers);
  for (;;) {
    DWORD needed = 0;
    const auto bytes = static_cast<DWORD>(bases.size() * sizeof(void*));
    if (K32EnumDeviceDrivers(bases.data(), bytes, &needed) == 0) {
      return std::unexpected(LastError(L"EnumDeviceDrivers"));
    }
    if (needed <= bytes) {
      bases.resize(needed / sizeof(void*));
      break;
    }
    bases.resize((needed / sizeof(void*)) + kInitialDrivers);
  }
  if (!bases.empty() && std::ranges::all_of(bases, [](void* base) { return base == nullptr; })) {
    return std::unexpected(Error::Win32(kErrorPrivilegeNotHeld,
                                        L"EnumDeviceDrivers: every driver address is withheld"));
  }
  std::vector<KernelDriver> drivers;
  drivers.reserve(bases.size());
  for (void* const base : bases) {
    KernelDriver driver{.base = static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(base)),
                        .path = {}};
    // A base of 0 (withheld) would name whichever driver the lookup meets first.
    for (DWORD size = kInitialNameChars; driver.base != 0 && size <= kMaxNameChars; size *= 2) {
      std::wstring path(size, L'\0');
      const DWORD length = K32GetDeviceDriverFileNameW(base, path.data(), size);
      if (length == 0) {
        break;
      }
      if (length < size - 1) {
        path.resize(length);
        driver.path = std::move(path);
        break;
      }
    }
    drivers.push_back(std::move(driver));
  }
  return drivers;
}

}  // namespace qi::native
