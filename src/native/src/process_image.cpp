#include "qi/native/process_image.h"

#include <windows.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <vector>

#include "layouts/layout_readers.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "nt/ntdll.h"
#include "process_info.h"
#include "process_memory.h"
#include "qi/common/error.h"
#include "qi/native/windows_build.h"
#include "remote_memory.h"

namespace qi::native {

Result<std::uint64_t> QueryImageBase(void* process, const SystemCalls& calls) {
  auto* const handle = static_cast<HANDLE>(process);
  const Result<WindowsBuild> build = QueryWindowsBuild();
  if (!build) {
    return std::unexpected(build.error());
  }
  const auto* row =
      layouts::FindRow(layouts::PebLoaderRows(), build->build, layouts::ProcessWidth::k64);
  if (row == nullptr) {
    return std::unexpected(Error::Win32(
        ERROR_NOT_SUPPORTED, std::format(L"no PEB layout row for build {}", build->build)));
  }
  const Result<std::uint64_t> peb = QueryPebAddress(handle, layouts::ProcessWidth::k64);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  return ReadImageBase(ProcessRemoteMemory(handle, calls), *peb, row->offsets,
                       layouts::ProcessWidth::k64);
}

Result<ProcessFlags> QueryProcessFlags(void* process) {
  const nt::NtQueryInformationProcessFn query = nt::Ntdll().query_information_process;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll!NtQueryInformationProcess"));
  }
  nt::ProcessExtendedBasicInformation info{};
  info.size = sizeof(info);
  ULONG returned = 0;
  const NTSTATUS status = query(static_cast<HANDLE>(process), nt::kProcessBasicInformation, &info,
                                sizeof(info), &returned);
  if (status < 0) {
    return std::unexpected(
        Error::NtStatus(status, L"NtQueryInformationProcess(ProcessBasicInformation, extended)"));
  }
  // A short reply, or one whose process ID is not the handle's, is a layout this build does not
  // fill: not known.
  if (returned < sizeof(info) || info.basic_info.UniqueProcessId != GetProcessId(process)) {
    return std::unexpected(Error::Win32(
        ERROR_INVALID_DATA,
        std::format(L"NtQueryInformationProcess(ProcessBasicInformation, extended): {} bytes, "
                    L"process ID {}",
                    returned, info.basic_info.UniqueProcessId)));
  }
  return ProcessFlags{.secure = (info.flags & nt::kIsSecureProcess) != 0,
                      .deleting = (info.flags & nt::kIsProcessDeleting) != 0};
}

Result<std::vector<std::byte>> ReadProcessRange(void* process, ByteRange range,
                                                const SystemCalls& calls) {
  std::vector<std::byte> bytes(static_cast<std::size_t>(range.count));
  const Result<void> read =
      ReadProcessBytes(static_cast<HANDLE>(process), range.offset, bytes, calls);
  if (!read) {
    return std::unexpected(read.error());
  }
  return bytes;
}

Result<MemoryRegion> QueryRegion(void* process, std::uint64_t address) {
  MEMORY_BASIC_INFORMATION info{};
  if (VirtualQueryEx(static_cast<HANDLE>(process),
                     std::bit_cast<const void*>(static_cast<std::uintptr_t>(address)), &info,
                     sizeof(info)) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"VirtualQueryEx(0x{:X})", address)));
  }
  return MemoryRegion{.allocation_base = static_cast<std::uint64_t>(
                          std::bit_cast<std::uintptr_t>(info.AllocationBase)),
                      .image = info.State != MEM_FREE && info.Type == MEM_IMAGE,
                      .protection = info.Protect};
}

}  // namespace qi::native
