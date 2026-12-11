// Probes of the reserved fields of the system information classes 5, 8, 0x17 and 2: each reads
// this process or this system through the layout row and compares the fields with documented
// calls made before and after, or checks bounds where no documented call gives the field.

#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "layouts/layout_table.h"
#include "layouts/system_information.h"
#include "probes/probe_list.h"
#include "probes/system_checks.h"
#include "process_info.h"
#include "qi/native/processes.h"
#include "system_queries.h"

namespace qi::native::probes {
namespace {

[[nodiscard]] Outcome Unavailable(std::wstring reason) {
  return std::unexpected(std::move(reason));
}

// `field` read between two documented reads of a counter that only grows.
[[nodiscard]] std::optional<std::wstring> OutsideBracket(const wchar_t* field, std::uint64_t value,
                                                         std::uint64_t before,
                                                         std::uint64_t after) {
  if (value < before || value > after) {
    return std::format(L"{} is {}, documented reads gave {} before and {} after", field, value,
                       before, after);
  }
  return std::nullopt;
}

struct DocumentedReads {
  ProcessTimes times;
  ProcessMemory memory;
  IoCounters io;
  // PROCESS_MEMORY_COUNTERS_EX2::PrivateWorkingSetSize; nullopt skips the bracket.
  std::optional<std::uint64_t> private_working_set;
};

[[nodiscard]] std::optional<std::uint64_t> PrivateWorkingSetOfThisProcess() {
  PROCESS_MEMORY_COUNTERS_EX2 counters{};
  counters.cb = sizeof(counters);
  if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                              reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                              sizeof(counters)) == FALSE) {
    return std::nullopt;
  }
  // 19045 accepts the EX2 size and leaves PrivateWorkingSetSize 0; a 0 read skips the bracket,
  // which only weakens the check.
  if (counters.PrivateWorkingSetSize == 0) {
    return std::nullopt;
  }
  return counters.PrivateWorkingSetSize;
}

[[nodiscard]] Result<DocumentedReads> ReadThisProcess() {
  const ProcessHandle self = ProcessHandle::Current();
  Result<ProcessTimes> times = self.Times();
  if (!times) {
    return std::unexpected(times.error());
  }
  Result<ProcessMemory> memory = self.Memory();
  if (!memory) {
    return std::unexpected(memory.error());
  }
  Result<IoCounters> io = self.Io();
  if (!io) {
    return std::unexpected(io.error());
  }
  return DocumentedReads{.times = *times,
                         .memory = *memory,
                         .io = *io,
                         .private_working_set = PrivateWorkingSetOfThisProcess()};
}

[[nodiscard]] Result<std::uint32_t> ToolhelpParentOfThisProcess() {
  const Result<std::vector<ToolhelpProcess>> processes = ToolhelpProcesses();
  if (!processes) {
    return std::unexpected(processes.error());
  }
  const DWORD self = GetCurrentProcessId();
  for (const ToolhelpProcess& process : *processes) {
    if (process.pid == self) {
      return process.parent_pid;
    }
  }
  return std::unexpected(Error::Win32(ERROR_NOT_FOUND, L"Toolhelp32 entry of this process"));
}

[[nodiscard]] std::uint64_t PageSize() noexcept {
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  return info.dwPageSize;
}

// `reply_bytes`: the class 5 reply buffer, resident while the system wrote the record.
[[nodiscard]] Outcome CheckRecord(const SystemProcessRecord& record, const DocumentedReads& before,
                                  const DocumentedReads& after, std::uint32_t parent,
                                  std::wstring_view image_name, std::uint64_t reply_bytes) {
  if (record.create_time != before.times.create) {
    return Unavailable(std::format(L"CreateTime is {}, GetProcessTimes gives {}",
                                   record.create_time, before.times.create));
  }
  if (record.parent_pid != parent) {
    return Unavailable(std::format(L"InheritedFromUniqueProcessId is {}, Toolhelp32 gives {}",
                                   record.parent_pid, parent));
  }
  if (!EqualsIgnoringCase(record.name, image_name)) {
    return Unavailable(std::format(L"ImageName is '{}', expected '{}'", record.name, image_name));
  }
  if (record.private_working_set > record.working_set) {
    return Unavailable(std::format(L"WorkingSetPrivateSize {} exceeds WorkingSetSize {}",
                                   record.private_working_set, record.working_set));
  }
  // A size, not a counter, and the process's memory moves between the reads: the query's reply
  // buffer (reply_bytes, zero-filled, plus the pages it partly covers) is resident at the query and
  // can be freed before `after`, and a working-set trim can come at any point. Only an upper bound
  // holds: the larger documented read plus the reply buffer. A row shifted to the neighboring
  // fields reads the hard-fault count with the thread high-water mark in its upper half, at least 4
  // GiB, which the WorkingSetSize bound above refuses: that check alone refuses the shift where the
  // EX2 field is not filled.
  if (before.private_working_set && after.private_working_set) {
    // Two pages more: the heap block is not page aligned, and a block past the large-block
    // threshold is its own region with a header page.
    const std::uint64_t high = std::max(*before.private_working_set, *after.private_working_set) +
                               reply_bytes + (2 * PageSize());
    if (record.private_working_set > high) {
      return Unavailable(std::format(
          L"WorkingSetPrivateSize is {}, above PrivateWorkingSetSize reads {} and {} plus the "
          L"{}-byte reply",
          record.private_working_set, *before.private_working_set, *after.private_working_set,
          reply_bytes));
    }
  }
  const std::array checks = {
      OutsideBracket(L"KernelTime", record.kernel_time, before.times.kernel, after.times.kernel),
      OutsideBracket(L"UserTime", record.user_time, before.times.user, after.times.user),
      OutsideBracket(L"PageFaultCount", record.page_faults, before.memory.page_faults,
                     after.memory.page_faults),
      OutsideBracket(L"ReadOperationCount", record.io.read_operations, before.io.read_operations,
                     after.io.read_operations),
      OutsideBracket(L"WriteOperationCount", record.io.write_operations, before.io.write_operations,
                     after.io.write_operations),
      OutsideBracket(L"OtherOperationCount", record.io.other_operations, before.io.other_operations,
                     after.io.other_operations),
      OutsideBracket(L"ReadTransferCount", record.io.read_bytes, before.io.read_bytes,
                     after.io.read_bytes),
      OutsideBracket(L"WriteTransferCount", record.io.write_bytes, before.io.write_bytes,
                     after.io.write_bytes),
      OutsideBracket(L"OtherTransferCount", record.io.other_bytes, before.io.other_bytes,
                     after.io.other_bytes),
  };
  for (const std::optional<std::wstring>& problem : checks) {
    if (problem) {
      return Unavailable(*problem);
    }
  }
  return {};
}

[[nodiscard]] std::uint32_t ProcessorsInThisThreadsGroup() noexcept {
  GROUP_AFFINITY affinity{};
  if (GetThreadGroupAffinity(GetCurrentThread(), &affinity) == FALSE) {
    return 0;
  }
  return GetActiveProcessorCount(affinity.Group);
}

// One read of this process's entry through `offsets`, between two documented reads.
[[nodiscard]] Outcome CheckOnce(const layouts::SystemProcessOffsets& offsets) {
  const Result<std::wstring> image = ModuleFileName(nullptr);
  if (!image) {
    return Unavailable(image.error().ToString());
  }
  const Result<std::uint32_t> parent = ToolhelpParentOfThisProcess();
  if (!parent) {
    return Unavailable(parent.error().ToString());
  }
  const Result<DocumentedReads> before = ReadThisProcess();
  if (!before) {
    return Unavailable(before.error().ToString());
  }
  const Result<SystemProcessList> list = QuerySystemProcessesWith(offsets, kDefaultProcessBuffer);
  if (!list) {
    return Unavailable(list.error().ToString());
  }
  const Result<DocumentedReads> after = ReadThisProcess();
  if (!after) {
    return Unavailable(after.error().ToString());
  }
  const DWORD self = GetCurrentProcessId();
  for (const SystemProcessRecord& record : list->records) {
    if (record.pid == self) {
      return CheckRecord(record, *before, *after, *parent, FileNamePart(*image),
                         list->buffer_bytes);
    }
  }
  return Unavailable(
      std::format(L"no entry for this process ({}) among {}", self, list->records.size()));
}

}  // namespace

Outcome CheckSystemProcessOffsets(const layouts::SystemProcessOffsets& offsets) {
  // The counters move between the reads: one retry.
  const Outcome first = CheckOnce(offsets);
  return first ? first : CheckOnce(offsets);
}

Outcome ProbeSystemProcessLayout(const Context& context) {
  const auto* row =
      layouts::FindRow(layouts::SystemProcessRows(), context.build, layouts::ProcessWidth::k64);
  if (row == nullptr) {
    return Unavailable(std::format(L"no layout row for build {}", context.build));
  }
  return CheckSystemProcessOffsets(row->offsets);
}

Outcome ProbeProcessorCounters(const Context& /*context*/) {
  const Result<std::vector<ProcessorCounters>> first = QueryProcessorCounters();
  if (!first) {
    return Unavailable(first.error().ToString());
  }
  const Result<std::vector<ProcessorCounters>> second = QueryProcessorCounters();
  if (!second) {
    return Unavailable(second.error().ToString());
  }
  const std::uint32_t expected = ProcessorsInThisThreadsGroup();
  if (first->size() != expected || second->size() != expected) {
    return Unavailable(
        std::format(L"{} processors decoded, the thread's group has {}", first->size(), expected));
  }
  for (std::size_t i = 0; i < first->size(); ++i) {
    const ProcessorCounters& a = first->at(i);
    const ProcessorCounters& b = second->at(i);
    if (a.dpc + a.interrupt > a.kernel) {
      return Unavailable(
          std::format(L"processor {}: DpcTime {} plus InterruptTime {} exceed "
                      L"KernelTime {}",
                      i, a.dpc, a.interrupt, a.kernel));
    }
    if (b.dpc < a.dpc || b.interrupt < a.interrupt || b.interrupt_count < a.interrupt_count ||
        b.dpc_count < a.dpc_count) {
      return Unavailable(std::format(L"processor {}: a DPC or interrupt counter went down", i));
    }
  }
  return {};
}

Outcome ProbeSystemPerformance(const Context& /*context*/) {
  const Result<IoCounters> first = QuerySystemIo();
  if (!first) {
    return Unavailable(first.error().ToString());
  }
  const Result<IoCounters> second = QuerySystemIo();
  if (!second) {
    return Unavailable(second.error().ToString());
  }
  if (second->read_bytes < first->read_bytes || second->write_bytes < first->write_bytes ||
      second->other_bytes < first->other_bytes ||
      second->read_operations < first->read_operations ||
      second->write_operations < first->write_operations ||
      second->other_operations < first->other_operations) {
    return Unavailable(L"an I/O counter went down between two reads");
  }
  // CommitLimit changes only when a paging file grows or shrinks: one retry.
  std::optional<std::wstring> mismatch;
  for (int attempt = 0; attempt < 2; ++attempt) {
    const Result<std::uint32_t> pages = QueryCommitLimitPages();
    if (!pages) {
      return Unavailable(pages.error().ToString());
    }
    PERFORMANCE_INFORMATION info{};
    info.cb = sizeof(info);
    if (K32GetPerformanceInfo(&info, sizeof(info)) == FALSE) {
      const DWORD error = GetLastError();
      return Unavailable(Error::Win32(error, L"GetPerformanceInfo").ToString());
    }
    if (*pages == info.CommitLimit) {
      return {};
    }
    mismatch = std::format(L"CommitLimit is {} pages, GetPerformanceInfo gives {}", *pages,
                           info.CommitLimit);
  }
  return Unavailable(mismatch.value_or(L""));
}

}  // namespace qi::native::probes
