// The NtQuerySystemInformation classes behind processes.h: process list, processor counters and
// system I/O. Each reads the reserved fields through the layout row for the running build.

#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <vector>

#include "layouts/layout_table.h"
#include "layouts/system_information.h"
#include "nt/ntdll.h"
#include "nt/query_buffer.h"
#include "qi/native/processes.h"
#include "qi/native/windows_build.h"
#include "system_queries.h"

namespace qi::native {
namespace {

// The first buffer for the processor classes: 64 processors of either entry.
constexpr std::size_t kProcessorBuffer = std::size_t{64} * 0x30;

// The row of `rows` covering the running build; ERROR_NOT_SUPPORTED naming `table` otherwise.
template <typename Offsets>
[[nodiscard]] Result<Offsets> RowForThisBuild(std::span<const layouts::LayoutRow<Offsets>> rows,
                                              const wchar_t* table) {
  const Result<WindowsBuild> build = QueryWindowsBuild();
  if (!build) {
    return std::unexpected(build.error());
  }
  const auto* row = layouts::FindRow(rows, build->build, layouts::ProcessWidth::k64);
  if (row == nullptr) {
    return std::unexpected(Error::Win32(
        ERROR_NOT_SUPPORTED, std::format(L"{} layout: no row for build {}", table, build->build)));
  }
  return row->offsets;
}

struct Reply {
  std::vector<std::byte> bytes;  // Resized to the length the call returned.
  std::size_t allocated = 0;     // The buffer size the successful call was given.
};

// NtQuerySystemInformation(`information_class`) with a growing buffer.
[[nodiscard]] Result<Reply> QuerySystem(ULONG information_class, std::size_t initial,
                                        const wchar_t* operation) {
  const nt::NtQuerySystemInformationFn query = nt::Ntdll().query_system_information;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll!NtQuerySystemInformation"));
  }
  ULONG written = 0;
  Result<std::vector<std::byte>> buffer = nt::QueryGrowing(
      initial, operation, [query, information_class, &written](void* data, std::size_t size) {
        written = 0;
        const NTSTATUS status = query(information_class, data, static_cast<ULONG>(size), &written);
        return nt::QueryStatus{.status = status, .needed = written};
      });
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  Reply reply{.bytes = std::move(*buffer), .allocated = 0};
  reply.allocated = reply.bytes.size();
  if (written < reply.bytes.size()) {
    reply.bytes.resize(written);
  }
  return reply;
}

}  // namespace

Result<SystemProcessList> QuerySystemProcesses(std::size_t initial_buffer) {
  const Result<layouts::SystemProcessOffsets> offsets =
      RowForThisBuild(layouts::SystemProcessRows(), L"SystemProcessInformation");
  if (!offsets) {
    return std::unexpected(offsets.error());
  }
  return QuerySystemProcessesWith(*offsets, initial_buffer);
}

Result<SystemProcessList> QuerySystemProcessesWith(const layouts::SystemProcessOffsets& offsets,
                                                   std::size_t initial_buffer) {
  Result<Reply> reply = QuerySystem(nt::kSystemProcessInformation, initial_buffer,
                                    L"NtQuerySystemInformation(SystemProcessInformation)");
  if (!reply) {
    return std::unexpected(reply.error());
  }
  Result<std::vector<SystemProcessRecord>> records =
      layouts::DecodeSystemProcesses(reply->bytes, offsets);
  if (!records) {
    return std::unexpected(records.error());
  }
  return SystemProcessList{.records = std::move(*records), .buffer_bytes = reply->allocated};
}

Result<std::vector<ProcessorCounters>> QueryProcessorCounters() {
  const Result<layouts::ProcessorPerformanceOffsets> performance_offsets = RowForThisBuild(
      layouts::ProcessorPerformanceRows(), L"SystemProcessorPerformanceInformation");
  if (!performance_offsets) {
    return std::unexpected(performance_offsets.error());
  }
  const Result<layouts::InterruptOffsets> interrupt_offsets =
      RowForThisBuild(layouts::InterruptRows(), L"SystemInterruptInformation");
  if (!interrupt_offsets) {
    return std::unexpected(interrupt_offsets.error());
  }
  const Result<Reply> performance =
      QuerySystem(nt::kSystemProcessorPerformanceInformation, kProcessorBuffer,
                  L"NtQuerySystemInformation(SystemProcessorPerformanceInformation)");
  if (!performance) {
    return std::unexpected(performance.error());
  }
  const Result<Reply> interrupts =
      QuerySystem(nt::kSystemInterruptInformation, kProcessorBuffer,
                  L"NtQuerySystemInformation(SystemInterruptInformation)");
  if (!interrupts) {
    return std::unexpected(interrupts.error());
  }
  const Result<std::size_t> processors =
      layouts::ProcessorEntries(performance->bytes.size(), interrupts->bytes.size());
  if (!processors) {
    return std::unexpected(processors.error());
  }
  return layouts::DecodeProcessorCounters(
      {.performance = performance->bytes, .interrupts = interrupts->bytes}, *processors,
      *performance_offsets, *interrupt_offsets);
}

Result<IoCounters> QuerySystemIo() {
  const Result<layouts::SystemPerformanceOffsets> offsets =
      RowForThisBuild(layouts::SystemPerformanceRows(), L"SystemPerformanceInformation");
  if (!offsets) {
    return std::unexpected(offsets.error());
  }
  const Result<Reply> reply =
      QuerySystem(nt::kSystemPerformanceInformation, offsets->first_buffer,
                  L"NtQuerySystemInformation(SystemPerformanceInformation)");
  if (!reply) {
    return std::unexpected(reply.error());
  }
  return layouts::DecodeSystemIo(reply->bytes, *offsets);
}

Result<std::uint32_t> QueryCommitLimitPages() {
  const Result<layouts::SystemPerformanceOffsets> offsets =
      RowForThisBuild(layouts::SystemPerformanceRows(), L"SystemPerformanceInformation");
  if (!offsets) {
    return std::unexpected(offsets.error());
  }
  const Result<Reply> reply =
      QuerySystem(nt::kSystemPerformanceInformation, offsets->first_buffer,
                  L"NtQuerySystemInformation(SystemPerformanceInformation)");
  if (!reply) {
    return std::unexpected(reply.error());
  }
  return layouts::DecodeCommitLimit(reply->bytes, *offsets);
}

}  // namespace qi::native
