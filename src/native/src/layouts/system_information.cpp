#include "layouts/system_information.h"

#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include "nt/query_buffer.h"

namespace qi::native::layouts {
namespace {

// The probe checks every row on every startup.
constexpr std::array kSystemProcessRows = {
    LayoutRow<SystemProcessOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::k64,
        .offsets = {.private_working_set = 0x08,
                    .create_time = 0x20,
                    .user_time = 0x28,
                    .kernel_time = 0x30,
                    .parent_pid = 0x58,
                    .page_faults = 0x80,
                    .io = 0xD0},
        .verified_x64 = {},
        .verified_arm64 = {},
    },
};

constexpr std::array kProcessorPerformanceRows = {
    LayoutRow<ProcessorPerformanceOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::k64,
        .offsets = {.dpc_time = 0x18, .interrupt_time = 0x20, .interrupt_count = 0x28},
        .verified_x64 = {},
        .verified_arm64 = {},
    },
};

constexpr std::array kInterruptRows = {
    LayoutRow<InterruptOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::k64,
        .offsets = {.dpc_count = 0x04},
        .verified_x64 = {},
        .verified_arm64 = {},
    },
};

constexpr std::array kSystemPerformanceRows = {
    LayoutRow<SystemPerformanceOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::k64,
        .offsets = {.read_bytes = 0x08,
                    .read_operations = 0x20,
                    .commit_limit = 0x34,
                    .minimum_size = 0x38,
                    .first_buffer = 0x400},
        .verified_x64 = {},
        .verified_arm64 = {},
    },
};

static_assert(sizeof(SYSTEM_PROCESS_INFORMATION) == kSystemProcessEntrySize);
static_assert(sizeof(SYSTEM_THREAD_INFORMATION) == kSystemThreadSize);
static_assert(sizeof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION) == kProcessorPerformanceEntrySize);
static_assert(sizeof(SYSTEM_INTERRUPT_INFORMATION) == kInterruptEntrySize);

// NextEntryOffset keeps each entry 8-byte aligned.
constexpr std::size_t kEntryAlignment = 8;
constexpr std::size_t kIoCounterSize = sizeof(std::uint64_t);
// ReadOperationCount through OtherTransferCount.
constexpr std::size_t kIoCounters = 6;

// Every field a row names ends inside its entry: a field past it would read the thread array or
// the next entry.
[[nodiscard]] constexpr bool Fits(const SystemProcessOffsets& o) noexcept {
  constexpr std::size_t kU64 = sizeof(std::uint64_t);
  return o.private_working_set + kU64 <= kSystemProcessEntrySize &&
         o.create_time + kU64 <= kSystemProcessEntrySize &&
         o.user_time + kU64 <= kSystemProcessEntrySize &&
         o.kernel_time + kU64 <= kSystemProcessEntrySize &&
         o.parent_pid + kU64 <= kSystemProcessEntrySize &&
         o.page_faults + sizeof(std::uint32_t) <= kSystemProcessEntrySize &&
         o.io + (kIoCounters * kIoCounterSize) <= kSystemProcessEntrySize;
}
[[nodiscard]] constexpr bool Fits(const ProcessorPerformanceOffsets& o) noexcept {
  return o.dpc_time + sizeof(std::uint64_t) <= kProcessorPerformanceEntrySize &&
         o.interrupt_time + sizeof(std::uint64_t) <= kProcessorPerformanceEntrySize &&
         o.interrupt_count + sizeof(std::uint32_t) <= kProcessorPerformanceEntrySize;
}
[[nodiscard]] constexpr bool Fits(const InterruptOffsets& o) noexcept {
  return o.dpc_count + sizeof(std::uint32_t) <= kInterruptEntrySize;
}
[[nodiscard]] constexpr bool Fits(const SystemPerformanceOffsets& o) noexcept {
  return o.read_bytes + (3 * sizeof(std::uint64_t)) <= o.minimum_size &&
         o.read_operations + (3 * sizeof(std::uint32_t)) <= o.minimum_size &&
         o.commit_limit + sizeof(std::uint32_t) <= o.minimum_size;
}
template <typename Rows>
[[nodiscard]] constexpr bool AllFit(const Rows& rows) noexcept {
  return std::ranges::all_of(rows, [](const auto& row) { return Fits(row.offsets); });
}
static_assert(AllFit(kSystemProcessRows));
static_assert(AllFit(kProcessorPerformanceRows));
static_assert(AllFit(kInterruptRows));
static_assert(AllFit(kSystemPerformanceRows));
constexpr std::size_t kOperationCountSize = sizeof(std::uint32_t);

[[nodiscard]] Error InvalidData(std::wstring what) {
  return Error::Win32(ERROR_INVALID_DATA, std::move(what));
}

// Reads every field of one entry at `at`; the problem, naming the field where one is wrong, when
// a field or the name falls outside `buffer` or a PID does not fit 32 bits.
[[nodiscard]] std::expected<SystemProcessRecord, std::wstring> DecodeEntry(
    std::span<const std::byte> buffer, std::size_t at, const SystemProcessOffsets& offsets) {
  const auto u64 = [&](std::size_t field) { return nt::ReadAt<std::uint64_t>(buffer, at + field); };
  const auto u32 = [&](std::size_t field) { return nt::ReadAt<std::uint32_t>(buffer, at + field); };
  const auto threads = u32(offsetof(SYSTEM_PROCESS_INFORMATION, NumberOfThreads));
  const auto image =
      nt::ReadAt<UNICODE_STRING>(buffer, at + offsetof(SYSTEM_PROCESS_INFORMATION, ImageName));
  const auto priority =
      nt::ReadAt<std::int32_t>(buffer, at + offsetof(SYSTEM_PROCESS_INFORMATION, BasePriority));
  const auto pid = u64(offsetof(SYSTEM_PROCESS_INFORMATION, UniqueProcessId));
  const auto handles = u32(offsetof(SYSTEM_PROCESS_INFORMATION, HandleCount));
  const auto session = u32(offsetof(SYSTEM_PROCESS_INFORMATION, SessionId));
  const auto virtual_size = u64(offsetof(SYSTEM_PROCESS_INFORMATION, VirtualSize));
  const auto peak_working_set = u64(offsetof(SYSTEM_PROCESS_INFORMATION, PeakWorkingSetSize));
  const auto working_set = u64(offsetof(SYSTEM_PROCESS_INFORMATION, WorkingSetSize));
  const auto pagefile = u64(offsetof(SYSTEM_PROCESS_INFORMATION, PagefileUsage));
  const auto private_working_set = u64(offsets.private_working_set);
  const auto create_time = u64(offsets.create_time);
  const auto user_time = u64(offsets.user_time);
  const auto kernel_time = u64(offsets.kernel_time);
  const auto parent = u64(offsets.parent_pid);
  const auto page_faults = u32(offsets.page_faults);
  std::array<std::uint64_t, kIoCounters> io{};
  for (std::size_t i = 0; i < io.size(); ++i) {
    const std::optional<std::uint64_t> counter = u64(offsets.io + (i * kIoCounterSize));
    if (!counter) {
      return std::unexpected(std::wstring(L"an I/O counter outside the buffer"));
    }
    io.at(i) = *counter;
  }
  if (!threads || !image || !priority || !pid || !handles || !session || !virtual_size ||
      !peak_working_set || !working_set || !pagefile || !private_working_set || !create_time ||
      !user_time || !kernel_time || !parent || !page_faults) {
    return std::unexpected(std::wstring(L"a field outside the buffer"));
  }
  // Process IDs are 32 bits (Toolhelp32, OpenProcess); wider is a wrong value or a wrong offset.
  constexpr std::uint64_t kMaxPid = std::numeric_limits<std::uint32_t>::max();
  if (*pid > kMaxPid) {
    return std::unexpected(std::format(L"UniqueProcessId 0x{:X} wider than 32 bits", *pid));
  }
  if (*parent > kMaxPid) {
    return std::unexpected(
        std::format(L"InheritedFromUniqueProcessId 0x{:X} wider than 32 bits", *parent));
  }
  std::optional<std::wstring> name = nt::StringInBuffer(buffer, *image);
  const auto& [read_operations, write_operations, other_operations, read_bytes, write_bytes,
               other_bytes] = io;
  if (!name) {
    return std::unexpected(std::wstring(L"the image name outside the buffer"));
  }
  return SystemProcessRecord{
      .pid = static_cast<std::uint32_t>(*pid),
      .parent_pid = static_cast<std::uint32_t>(*parent),
      .create_time = *create_time,
      .name = std::move(*name),
      .session_id = *session,
      .thread_count = *threads,
      .suspended = std::nullopt,  // DecodeSystemProcesses, from the thread records.
      .handle_count = *handles,
      .base_priority = *priority,
      .kernel_time = *kernel_time,
      .user_time = *user_time,
      .page_faults = *page_faults,
      .working_set = *working_set,
      .peak_working_set = *peak_working_set,
      .private_working_set = *private_working_set,
      .private_bytes = *pagefile,
      .virtual_size = *virtual_size,
      .io = IoCounters{.read_operations = read_operations,
                       .write_operations = write_operations,
                       .other_operations = other_operations,
                       .read_bytes = read_bytes,
                       .write_bytes = write_bytes,
                       .other_bytes = other_bytes},
  };
}

// Whether each thread of `process` waits suspended, by the thread records that follow its own in
// `entry`.
[[nodiscard]] std::optional<bool> AllSuspended(std::span<const std::byte> entry,
                                               const SystemProcessRecord& process) {
  const std::size_t count = process.thread_count;
  if ((entry.size() - kSystemProcessEntrySize) / kSystemThreadSize < count) {
    return std::nullopt;
  }
  bool suspended = count > 0;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t at = kSystemProcessEntrySize + (i * kSystemThreadSize);
    const auto owner = nt::ReadAt<std::uint64_t>(
        entry, at + offsetof(SYSTEM_THREAD_INFORMATION, ClientId.UniqueProcess));
    const auto state =
        nt::ReadAt<std::uint32_t>(entry, at + offsetof(SYSTEM_THREAD_INFORMATION, ThreadState));
    const auto reason =
        nt::ReadAt<std::uint32_t>(entry, at + offsetof(SYSTEM_THREAD_INFORMATION, WaitReason));
    if (owner != process.pid) {
      return std::nullopt;
    }
    suspended = suspended && state == kThreadStateWaiting && reason == kWaitReasonSuspended;
  }
  return suspended;
}

}  // namespace

std::span<const LayoutRow<SystemProcessOffsets>> SystemProcessRows() noexcept {
  return kSystemProcessRows;
}

std::span<const LayoutRow<ProcessorPerformanceOffsets>> ProcessorPerformanceRows() noexcept {
  return kProcessorPerformanceRows;
}

std::span<const LayoutRow<InterruptOffsets>> InterruptRows() noexcept { return kInterruptRows; }

std::span<const LayoutRow<SystemPerformanceOffsets>> SystemPerformanceRows() noexcept {
  return kSystemPerformanceRows;
}

Result<std::vector<SystemProcessRecord>> DecodeSystemProcesses(
    std::span<const std::byte> buffer, const SystemProcessOffsets& offsets) {
  std::vector<SystemProcessRecord> records;
  std::size_t at = 0;
  for (;;) {
    if (buffer.size() - at < kSystemProcessEntrySize) {
      return std::unexpected(InvalidData(std::format(
          L"SystemProcessInformation entry {} at 0x{:X}: truncated", records.size(), at)));
    }
    std::expected<SystemProcessRecord, std::wstring> record = DecodeEntry(buffer, at, offsets);
    if (!record) {
      return std::unexpected(InvalidData(std::format(
          L"SystemProcessInformation entry {} at 0x{:X}: {}", records.size(), at, record.error())));
    }
    records.push_back(std::move(*record));
    const std::optional<std::uint32_t> next = nt::ReadAt<std::uint32_t>(buffer, at);
    const auto read_threads = [&buffer, &records, at](std::size_t size) {
      SystemProcessRecord& read = records.back();
      read.suspended = AllSuspended(buffer.subspan(at, size), read);
    };
    if (!next || *next == 0) {
      read_threads(buffer.size() - at);
      return records;
    }
    if (*next % kEntryAlignment != 0 || *next < kSystemProcessEntrySize ||
        *next > buffer.size() - at) {
      return std::unexpected(InvalidData(
          std::format(L"SystemProcessInformation entry {} at 0x{:X}: next entry offset 0x{:X}",
                      records.size() - 1, at, *next)));
    }
    read_threads(*next);
    at += *next;
  }
}

Result<std::size_t> ProcessorEntries(std::size_t performance_bytes, std::size_t interrupt_bytes) {
  const std::size_t processors = performance_bytes / kProcessorPerformanceEntrySize;
  if (processors == 0 || performance_bytes % kProcessorPerformanceEntrySize != 0 ||
      interrupt_bytes != processors * kInterruptEntrySize) {
    return std::unexpected(
        InvalidData(std::format(L"processor counters: {} performance bytes, {} interrupt bytes",
                                performance_bytes, interrupt_bytes)));
  }
  return processors;
}

Result<std::vector<ProcessorCounters>> DecodeProcessorCounters(
    ProcessorReplies replies, std::size_t processors,
    const ProcessorPerformanceOffsets& performance_offsets,
    const InterruptOffsets& interrupt_offsets) {
  const auto [performance, interrupts] = replies;
  // Whole entries: a reply one byte short is refused even when the fields read lie before its
  // end.
  if (performance.size() / kProcessorPerformanceEntrySize < processors ||
      interrupts.size() / kInterruptEntrySize < processors) {
    return std::unexpected(
        InvalidData(std::format(L"processor counters: {} and {} bytes for {} processors",
                                performance.size(), interrupts.size(), processors)));
  }
  std::vector<ProcessorCounters> counters;
  counters.reserve(processors);
  for (std::size_t i = 0; i < processors; ++i) {
    const std::size_t at = i * kProcessorPerformanceEntrySize;
    const auto u64 = [&](std::size_t field) {
      return nt::ReadAt<std::uint64_t>(performance, at + field);
    };
    const auto idle = u64(offsetof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION, IdleTime));
    const auto kernel = u64(offsetof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION, KernelTime));
    const auto user = u64(offsetof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION, UserTime));
    const auto dpc = u64(performance_offsets.dpc_time);
    const auto interrupt = u64(performance_offsets.interrupt_time);
    const auto interrupt_count =
        nt::ReadAt<std::uint32_t>(performance, at + performance_offsets.interrupt_count);
    const auto dpc_count = nt::ReadAt<std::uint32_t>(
        interrupts, (i * kInterruptEntrySize) + interrupt_offsets.dpc_count);
    if (!idle || !kernel || !user || !dpc || !interrupt || !interrupt_count || !dpc_count) {
      return std::unexpected(
          InvalidData(std::format(L"processor {} of {}: reply too short", i, processors)));
    }
    counters.push_back(ProcessorCounters{.idle = *idle,
                                         .kernel = *kernel,
                                         .user = *user,
                                         .dpc = *dpc,
                                         .interrupt = *interrupt,
                                         .interrupt_count = *interrupt_count,
                                         .dpc_count = *dpc_count});
  }
  return counters;
}

Result<IoCounters> DecodeSystemIo(std::span<const std::byte> reply,
                                  const SystemPerformanceOffsets& offsets) {
  if (reply.size() < offsets.minimum_size) {
    return std::unexpected(InvalidData(std::format(
        L"SystemPerformanceInformation: {} bytes, {} needed", reply.size(), offsets.minimum_size)));
  }
  std::array<std::uint64_t, 3> bytes{};
  std::array<std::uint32_t, 3> operations{};
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const auto transferred =
        nt::ReadAt<std::uint64_t>(reply, offsets.read_bytes + (i * kIoCounterSize));
    const auto count =
        nt::ReadAt<std::uint32_t>(reply, offsets.read_operations + (i * kOperationCountSize));
    if (!transferred || !count) {
      return std::unexpected(
          InvalidData(L"SystemPerformanceInformation: I/O counter outside the reply"));
    }
    bytes.at(i) = *transferred;
    operations.at(i) = *count;
  }
  const auto& [read_operations, write_operations, other_operations] = operations;
  const auto& [read_bytes, write_bytes, other_bytes] = bytes;
  return IoCounters{.read_operations = read_operations,
                    .write_operations = write_operations,
                    .other_operations = other_operations,
                    .read_bytes = read_bytes,
                    .write_bytes = write_bytes,
                    .other_bytes = other_bytes};
}

Result<std::uint32_t> DecodeCommitLimit(std::span<const std::byte> reply,
                                        const SystemPerformanceOffsets& offsets) {
  const std::optional<std::uint32_t> pages = nt::ReadAt<std::uint32_t>(reply, offsets.commit_limit);
  if (!pages || reply.size() < offsets.minimum_size) {
    return std::unexpected(
        InvalidData(L"SystemPerformanceInformation: CommitLimit outside the reply"));
  }
  return *pages;
}

}  // namespace qi::native::layouts
