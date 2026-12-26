#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/system_calls.h"

namespace qi::native {

// The base of the main image of `process` (a process HANDLE with PROCESS_QUERY_LIMITED_INFORMATION
// and PROCESS_VM_READ): PEB.ImageBaseAddress of the native PEB, which a WOW64 process has too.
// Fails with ERROR_NOT_SUPPORTED on a Windows build without a PEB layout row.
// The process can hold the read up: `calls` makes it.
[[nodiscard]] Result<std::uint64_t> QueryImageBase(void* process, const SystemCalls& calls);

// Flags the kernel keeps for a process (PROCESS_EXTENDED_BASIC_INFORMATION).
struct ProcessFlags {
  bool secure = false;    // IsSecureProcess: an IUM process, whose memory no other process reads.
  bool deleting = false;  // IsProcessDeleting: the process is ending.
};

// The flags of `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION). Fails when the query
// fails, returns a shorter structure or one whose process ID is not the handle's.
[[nodiscard]] Result<ProcessFlags> QueryProcessFlags(void* process);

// The bytes of `process`'s memory at `range` (ReadProcessMemory, from range.offset, range.count of
// them); fails unless every byte is read. The process can hold the read up: `calls` makes it.
[[nodiscard]] Result<std::vector<std::byte>> ReadProcessRange(void* process, ByteRange range,
                                                              const SystemCalls& calls);

// The memory region of a process at an address.
struct MemoryRegion {
  std::uint64_t allocation_base = 0;
  bool image = false;            // MEM_IMAGE.
  std::uint32_t protection = 0;  // PAGE_* of its pages; 0 where they are reserved alone.
};

// The region of `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION) at `address`
// (VirtualQueryEx).
[[nodiscard]] Result<MemoryRegion> QueryRegion(void* process, std::uint64_t address);

}  // namespace qi::native
