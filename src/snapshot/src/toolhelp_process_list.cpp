#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "qi/native/processes.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {
namespace {

void FillCounters(ProcessRow& row, const ProcessCounters& counters) {
  if (counters.times) {
    row.kernel_time = counters.times->kernel;
    row.user_time = counters.times->user;
  }
  if (counters.memory) {
    row.page_faults = counters.memory->page_faults;
    row.working_set = counters.memory->working_set;
    row.peak_working_set = counters.memory->peak_working_set;
    row.private_bytes = counters.memory->private_bytes;
  }
  if (counters.handle_count) {
    row.handle_count = *counters.handle_count;
  }
  if (counters.io) {
    row.io = *counters.io;
  }
}

// A listed entry's row: create time 0 until an open reads it.
[[nodiscard]] ProcessRow ListedRow(const native::ToolhelpProcess& process) {
  ProcessRow row;
  row.key = ProcessKey{.pid = process.pid, .create_time = 0};
  row.parent_pid = process.parent_pid;
  row.thread_count = process.thread_count;
  if (process.pid != kIdlePid) {
    row.name = process.exe_name;  // Toolhelp32 names PID 0 "[System Process]".
  }
  return row;
}

// `rows` with each row of `opened_now` taking its PID's entry in `relisted`, read while the new
// handles were held, and left out when `relisted` lacks its PID.
[[nodiscard]] std::vector<ProcessRow> Relisted(std::vector<ProcessRow> rows,
                                               std::span<const std::size_t> opened_now,
                                               std::span<const native::ToolhelpProcess> relisted) {
  std::map<std::uint32_t, const native::ToolhelpProcess*> by_pid;
  for (const native::ToolhelpProcess& process : relisted) {
    by_pid.emplace(process.pid, &process);
  }
  std::vector<bool> exited(rows.size(), false);
  for (const std::size_t index : opened_now) {
    ProcessRow& row = rows.at(index);
    const auto entry = by_pid.find(row.key.pid);
    if (entry == by_pid.end()) {
      exited.at(index) = true;
      continue;
    }
    row.name = entry->second->exe_name;
    row.parent_pid = entry->second->parent_pid;
    row.thread_count = entry->second->thread_count;
  }
  std::vector<ProcessRow> kept;
  kept.reserve(rows.size());
  for (std::size_t index = 0; index < rows.size(); ++index) {
    if (!exited.at(index)) {
      kept.push_back(std::move(rows.at(index)));
    }
  }
  return kept;
}

}  // namespace

Result<RawProcesses> ToolhelpProcessList::Take(ProcessHandleCache& handles) {
  const Result<std::vector<native::ToolhelpProcess>> listed = read_();
  if (!listed) {
    return std::unexpected(listed.error());
  }
  RawProcesses raw;
  raw.rows.reserve(listed->size());
  std::vector<std::size_t> opened_now;  // Rows keyed by an open made after the listing.
  for (const native::ToolhelpProcess& process : *listed) {
    ProcessRow row = ListedRow(process);
    if (process.pid != kIdlePid) {
      if (const Result<ProcessHandleCache::Opened> opened = handles.OpenByPid(process.pid)) {
        row.key = opened->key;
        FillCounters(row, opened->process->Counters());
        if (!opened->held) {
          opened_now.push_back(raw.rows.size());
        }
      }
    }
    raw.rows.push_back(std::move(row));
  }
  if (!opened_now.empty()) {
    const Result<std::vector<native::ToolhelpProcess>> relisted = read_();
    if (!relisted) {
      return std::unexpected(relisted.error());
    }
    raw.rows = Relisted(std::move(raw.rows), opened_now, *relisted);
  }
  const Result<native::SystemTimes> times = native::QuerySystemTimes();
  if (!times) {
    return std::unexpected(times.error());
  }
  for (ProcessRow& row : raw.rows) {
    if (row.key.pid == kIdlePid) {
      row.kernel_time = times->idle;
      row.user_time = 0;
    }
  }
  raw.system_times = *times;
  raw.taken = std::chrono::steady_clock::now();
  return raw;
}

}  // namespace qi::snapshot
