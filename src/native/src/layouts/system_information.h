#pragma once

// Layout rows and decoders for the NtQuerySystemInformation classes whose fields winternl.h
// leaves reserved: SystemProcessInformation (5), SystemProcessorPerformanceInformation (8),
// SystemInterruptInformation (0x17) and SystemPerformanceInformation (2). QInternals reads these
// classes of its own (64-bit) system only, so every row is 64-bit.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "layouts/layout_table.h"
#include "qi/common/expected.h"
#include "qi/native/processes.h"

namespace qi::native::layouts {

// Offsets of the reserved SYSTEM_PROCESS_INFORMATION fields QInternals reads.
struct SystemProcessOffsets {
  std::size_t private_working_set;  // WorkingSetPrivateSize (8 bytes)
  std::size_t create_time;          // CreateTime (8)
  std::size_t user_time;            // UserTime (8)
  std::size_t kernel_time;          // KernelTime (8)
  std::size_t parent_pid;           // InheritedFromUniqueProcessId (pointer)
  std::size_t page_faults;          // PageFaultCount (4)
  std::size_t io;                   // ReadOperationCount, then the five other counters (8 each)
};

// The entry sizes winternl.h gives (sizeof its structures, 64-bit), not layout rows:
// SYSTEM_PROCESS_INFORMATION before the first SYSTEM_THREAD_INFORMATION, and one processor's
// SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION and SYSTEM_INTERRUPT_INFORMATION.
inline constexpr std::size_t kSystemProcessEntrySize = 0x100;
inline constexpr std::size_t kProcessorPerformanceEntrySize = 0x30;
inline constexpr std::size_t kInterruptEntrySize = 0x18;

// The SYSTEM_THREAD_INFORMATION records after an entry, one per thread. winternl.h declares the
// structure; the two values, the kernel's KTHREAD_STATE and KWAIT_REASON, it does not.
inline constexpr std::size_t kSystemThreadSize = 0x50;
inline constexpr std::uint32_t kThreadStateWaiting = 5;
inline constexpr std::uint32_t kWaitReasonSuspended = 5;

// Offsets of the reserved SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION fields, and its size.
struct ProcessorPerformanceOffsets {
  std::size_t dpc_time;         // 8 bytes
  std::size_t interrupt_time;   // 8
  std::size_t interrupt_count;  // 4
};

// SYSTEM_INTERRUPT_INFORMATION: DpcCount.
struct InterruptOffsets {
  std::size_t dpc_count;  // 4 bytes
};

// SYSTEM_PERFORMANCE_INFORMATION: the I/O counters and CommitLimit (pages, for the probe).
struct SystemPerformanceOffsets {
  std::size_t read_bytes;       // IoReadTransferCount (8), then write and other (8 each)
  std::size_t read_operations;  // IoReadOperationCount (4), then write and other (4 each)
  std::size_t commit_limit;     // CommitLimit (4)
  std::size_t minimum_size;     // Bytes a reply must hold for the fields above
  std::size_t first_buffer;     // The first buffer size QuerySystemIo passes
};

[[nodiscard]] std::span<const LayoutRow<SystemProcessOffsets>> SystemProcessRows() noexcept;
[[nodiscard]] std::span<const LayoutRow<ProcessorPerformanceOffsets>>
ProcessorPerformanceRows() noexcept;
[[nodiscard]] std::span<const LayoutRow<InterruptOffsets>> InterruptRows() noexcept;
[[nodiscard]] std::span<const LayoutRow<SystemPerformanceOffsets>> SystemPerformanceRows() noexcept;

// Decodes a SystemProcessInformation reply: the entries chained by NextEntryOffset from offset
// 0. Fails with ERROR_INVALID_DATA, naming the entry, when an entry, its name or a chain offset
// falls outside `buffer`, an offset is not a multiple of 8 or does not advance, or a PID is wider
// than 32 bits (naming the field). Thread records that do not fit their entry, or whose process ID
// is not the entry's, leave the record's `suspended` unknown and refuse nothing.
[[nodiscard]] Result<std::vector<SystemProcessRecord>> DecodeSystemProcesses(
    std::span<const std::byte> buffer, const SystemProcessOffsets& offsets);

struct ProcessorReplies {
  std::span<const std::byte> performance;  // SystemProcessorPerformanceInformation
  std::span<const std::byte> interrupts;   // SystemInterruptInformation
};

// The processor count of two replies of `performance_bytes` and `interrupt_bytes`: fails with
// ERROR_INVALID_DATA unless both hold the same nonzero number of whole entries, so an entry that
// grew on a later build is refused instead of decoded at the wrong stride.
[[nodiscard]] Result<std::size_t> ProcessorEntries(std::size_t performance_bytes,
                                                   std::size_t interrupt_bytes);

// Decodes `processors` entries of each reply. Fails with ERROR_INVALID_DATA when either is short.
[[nodiscard]] Result<std::vector<ProcessorCounters>> DecodeProcessorCounters(
    ProcessorReplies replies, std::size_t processors,
    const ProcessorPerformanceOffsets& performance_offsets,
    const InterruptOffsets& interrupt_offsets);

// The I/O counters of a SystemPerformanceInformation reply; ERROR_INVALID_DATA when it is shorter
// than offsets.minimum_size.
[[nodiscard]] Result<IoCounters> DecodeSystemIo(std::span<const std::byte> reply,
                                                const SystemPerformanceOffsets& offsets);

// CommitLimit in pages from a SystemPerformanceInformation reply.
[[nodiscard]] Result<std::uint32_t> DecodeCommitLimit(std::span<const std::byte> reply,
                                                      const SystemPerformanceOffsets& offsets);

}  // namespace qi::native::layouts
