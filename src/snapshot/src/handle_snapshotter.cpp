#include "qi/snapshot/handle_snapshotter.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ratio>
#include <string>
#include <utility>
#include <vector>

#include "probe_choice.h"

namespace qi::snapshot {
namespace {

// The system time in the unit of ProcessKey::create_time: 100 ns since 1601.
[[nodiscard]] std::uint64_t FileTimeNow() {
  constexpr std::intmax_t kPerSecond = 10'000'000;
  using FileTime = std::chrono::duration<std::uint64_t, std::ratio<1, kPerSecond>>;
  constexpr std::chrono::seconds kFrom1601To1970{11'644'473'600};
  const auto now = std::chrono::system_clock::now().time_since_epoch() + kFrom1601To1970;
  return std::chrono::duration_cast<FileTime>(now).count();
}

}  // namespace

const HandleProcess* FindHandleProcess(const HandleSnapshot& snapshot, std::uint32_t pid) {
  const auto found = std::ranges::lower_bound(
      snapshot.processes, pid, {}, [](const HandleProcess& process) { return process.key.pid; });
  return found != snapshot.processes.end() && found->key.pid == pid ? &*found : nullptr;
}

Result<native::SystemHandleList> NtHandleTable::Read() {
  return native::QuerySystemHandles(initial_buffer_);
}

Result<native::SystemHandleList> UnavailableHandleTable::Read() {
  return std::unexpected(detail::Unavailable(L"handle table", reason_));
}

std::unique_ptr<HandleTable> ChooseHandleTable(const native::ProbeReport& report) {
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kHandleTableProbe)) {
    return std::make_unique<UnavailableHandleTable>(std::move(*reason));
  }
  return std::make_unique<NtHandleTable>();
}

HandleSnapshotter::HandleSnapshotter(std::unique_ptr<HandleTable> table,
                                     std::unique_ptr<ProcessList> processes,
                                     std::unique_ptr<ProcessOpener> opener)
    : table_(std::move(table)), processes_(std::move(processes)), handles_(std::move(opener)) {}

Result<std::shared_ptr<const HandleSnapshot>> HandleSnapshotter::Take(const std::stop_token& stop) {
  const auto canceled = [] {
    return std::unexpected(Error::Win32(kErrorCancelled, L"handle snapshot canceled"));
  };
  const std::uint64_t before = FileTimeNow();
  Result<native::SystemHandleList> table = table_->Read();
  if (!table) {
    return std::unexpected(table.error());
  }
  if (stop.stop_requested()) {
    return canceled();
  }
  Result<RawProcesses> raw = processes_->Take(handles_);
  if (!raw) {
    return std::unexpected(raw.error());
  }
  const std::uint64_t after = FileTimeNow();
  auto snapshot = std::make_shared<HandleSnapshot>();
  snapshot->taken = std::chrono::system_clock::now();
  snapshot->buffer_bytes = table->buffer_bytes;
  snapshot->processes.reserve(raw->rows.size());
  std::vector<ProcessKey> live;
  live.reserve(raw->rows.size());
  for (ProcessRow& row : raw->rows) {
    live.push_back(row.key);
    snapshot->processes.push_back(HandleProcess{.key = row.key, .name = std::move(row.name)});
  }
  std::ranges::sort(live);
  handles_.Retain(live);
  // A PID listed twice (a process that exited and one that took its PID) keeps its newest entry.
  std::ranges::sort(snapshot->processes, [](const HandleProcess& a, const HandleProcess& b) {
    return a.key.pid != b.key.pid ? a.key.pid < b.key.pid : a.key.create_time > b.key.create_time;
  });
  const auto duplicates = std::ranges::unique(snapshot->processes, {},
                                              [](const HandleProcess& p) { return p.key.pid; });
  snapshot->processes.erase(duplicates.begin(), duplicates.end());
  if (stop.stop_requested()) {
    return canceled();
  }
  snapshot->rows.reserve(table->handles.size());
  for (const native::SystemHandle& handle : table->handles) {
    const HandleProcess* process = FindHandleProcess(*snapshot, handle.pid);
    // A process created during the two reads can have the PID of the one that had the handle. A
    // later time than `after` is the clock set back, not a new process.
    if (process != nullptr && process->key.create_time > before &&
        process->key.create_time <= after) {
      process = nullptr;
    }
    snapshot->rows.push_back(HandleRow{
        .process = ProcessKey{.pid = handle.pid,
                              .create_time = process != nullptr ? process->key.create_time : 0},
        .listed = process != nullptr,
        .handle = handle.value,
        .object = handle.object,
        .access = handle.granted_access,
        .type_index = handle.type_index,
        .attributes = handle.attributes,
    });
  }
  std::ranges::sort(snapshot->rows, [](const HandleRow& a, const HandleRow& b) {
    return a.process.pid != b.process.pid ? a.process.pid < b.process.pid : a.handle < b.handle;
  });
  return std::shared_ptr<const HandleSnapshot>(std::move(snapshot));
}

}  // namespace qi::snapshot
