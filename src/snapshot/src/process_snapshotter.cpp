#include "qi/snapshot/process_snapshotter.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace qi::snapshot {
namespace {

constexpr double kPercent = 100.0;

[[nodiscard]] Error Cancelled() { return Error::Win32(kErrorCancelled, L"process snapshot"); }

[[nodiscard]] RowKind KindOf(std::uint32_t pid) noexcept {
  if (pid == kIdlePid) {
    return RowKind::kIdle;
  }
  return pid == kSystemPid ? RowKind::kSystem : RowKind::kProcess;
}

// The Interrupts row: every processor's DPC and interrupt time, under System.
[[nodiscard]] ProcessRow InterruptsRow(const std::vector<native::ProcessorCounters>& processors,
                                       std::optional<ProcessKey> system) {
  ProcessRow row;
  row.key = ProcessKey{.pid = kInterruptsPid, .create_time = 0};
  row.kind = RowKind::kInterrupts;
  row.parent_pid = kSystemPid;
  row.parent = system;
  InterruptCounts counts;
  std::uint64_t time = 0;
  for (const native::ProcessorCounters& processor : processors) {
    time += processor.dpc + processor.interrupt;
    counts.interrupts += processor.interrupt_count;
    counts.dpcs += processor.dpc_count;
  }
  row.kernel_time = time;
  row.user_time = 0;
  row.interrupts = counts;
  return row;
}

[[nodiscard]] std::uint64_t IoBytes(const native::IoCounters& io) noexcept {
  return io.read_bytes + io.write_bytes + io.other_bytes;
}

// Kernel plus user time; nullopt when either is unknown.
[[nodiscard]] std::optional<std::uint64_t> CpuTime(const ProcessRow& row) noexcept {
  if (!row.kernel_time || !row.user_time) {
    return std::nullopt;
  }
  return *row.kernel_time + *row.user_time;
}

// Each row's parent: the row of its parent PID created no later than it. A create time of 0
// (Toolhelp32, a process not opened) proves no order, so it links neither as parent nor as child;
// System is the exception as a parent, since it never exits and its PID names no other process.
// Idle and System are roots: System's parent PID is 0, which names no process.
void LinkParents(std::vector<ProcessRow>& rows) {
  std::map<std::uint32_t, const ProcessRow*> by_pid;
  for (const ProcessRow& row : rows) {
    by_pid.emplace(row.key.pid, &row);
  }
  for (ProcessRow& row : rows) {
    if (row.kind != RowKind::kProcess) {
      continue;
    }
    const auto found = by_pid.find(row.parent_pid);
    if (found == by_pid.end() || found->second->key == row.key) {
      continue;
    }
    const ProcessKey& parent = found->second->key;
    const bool ordered = row.key.create_time != 0 && parent.create_time != 0 &&
                         parent.create_time <= row.key.create_time;
    if (ordered || found->second->kind == RowKind::kSystem) {
      row.parent = parent;
    }
  }
}

void FillDeltas(std::vector<ProcessRow>& rows, const ProcessSnapshot& previous,
                const native::SystemTimes& before, const native::SystemTimes& now,
                std::chrono::steady_clock::duration elapsed) {
  const std::uint64_t system_before = before.kernel + before.user;
  const std::uint64_t system_now = now.kernel + now.user;
  const double seconds = std::chrono::duration<double>(elapsed).count();
  for (ProcessRow& row : rows) {
    const ProcessRow* old = previous.Find(row.key);
    if (old == nullptr) {
      continue;
    }
    const std::optional<std::uint64_t> cpu_before = CpuTime(*old);
    const std::optional<std::uint64_t> cpu_now = CpuTime(row);
    if (system_now > system_before && cpu_before && cpu_now && *cpu_now >= *cpu_before) {
      // GetSystemTimes may cover one processor group on a system with more than 64 logical
      // processors (not verified) while process times cover all: clamped at 100.
      row.cpu_percent = std::min(kPercent, kPercent * static_cast<double>(*cpu_now - *cpu_before) /
                                               static_cast<double>(system_now - system_before));
    }
    if (seconds > 0 && row.io && old->io && IoBytes(*row.io) >= IoBytes(*old->io)) {
      row.io_bytes_per_second = static_cast<std::uint64_t>(
          static_cast<double>(IoBytes(*row.io) - IoBytes(*old->io)) / seconds);
    }
  }
}

}  // namespace

const ProcessRow* ProcessSnapshot::Find(const ProcessKey& key) const noexcept {
  const auto found = std::ranges::lower_bound(rows, key, {}, &ProcessRow::key);
  return found != rows.end() && found->key == key ? &*found : nullptr;
}

ProcessDiff Diff(const ProcessSnapshot& prev, const ProcessSnapshot& next) {
  ProcessDiff diff;
  auto old = prev.rows.begin();
  auto now = next.rows.begin();
  while (old != prev.rows.end() || now != next.rows.end()) {
    if (now == next.rows.end() || (old != prev.rows.end() && old->key < now->key)) {
      diff.exited.push_back((old++)->key);
    } else if (old == prev.rows.end() || now->key < old->key) {
      diff.added.push_back((now++)->key);
    } else {
      if (*old != *now) {
        diff.changed.push_back(now->key);
      }
      ++old;
      ++now;
    }
  }
  return diff;
}

ProcessSnapshotter::ProcessSnapshotter(std::unique_ptr<ProcessList> processes,
                                       std::unique_ptr<ProcessorSource> processors,
                                       std::unique_ptr<ProcessOpener> opener, AccountLookup lookup,
                                       std::unique_ptr<GuiResources> gui,
                                       std::unique_ptr<ServiceList> services)
    : processes_(std::move(processes)),
      processors_(std::move(processors)),
      handles_(std::move(opener)),
      accounts_(std::move(lookup)),
      gui_(std::move(gui)),
      services_(std::move(services)) {}

Result<UserAccount> ProcessSnapshotter::User(OpenedProcess& process, Kept& kept) {
  if (!kept.sid) {
    kept.sid = process.User();
  }
  const Result<native::UserSid>& sid = *kept.sid;
  if (!sid) {
    return std::unexpected(sid.error());
  }
  return UserAccount{.sid = sid->text, .name = accounts_.Find(*sid)};
}

void ProcessSnapshotter::FillServices(std::vector<ProcessRow>& rows) {
  Result<std::vector<native::ServiceProcess>> active = services_->Active();
  std::map<std::uint32_t, std::vector<std::wstring>> by_pid;
  if (active) {
    for (native::ServiceProcess& service : *active) {
      by_pid[service.pid].push_back(std::move(service.name));
    }
  }
  for (ProcessRow& row : rows) {
    if (row.kind != RowKind::kProcess && row.kind != RowKind::kSystem) {
      continue;
    }
    if (!active) {
      row.services = std::unexpected(active.error());
      continue;
    }
    std::vector<std::wstring> names;
    if (const auto found = by_pid.find(row.key.pid); found != by_pid.end()) {
      names = std::move(found->second);  // One row per PID.
      std::ranges::sort(names);
    }
    row.services = std::move(names);
  }
}

void ProcessSnapshotter::FillColumns(ProcessRow& row, ColumnSet columns) {
  if (columns.Without(Column::kServices).empty()) {
    return;
  }
  const Result<std::shared_ptr<OpenedProcess>> opened =
      handles_.Get(row.key, native::ProcessAccess::kQueryLimited);
  if (!opened) {
    row.open_error = opened.error();
    const auto failed = std::unexpected(opened.error());
    if (columns.Has(Column::kUser)) {
      row.user = failed;
    }
    if (columns.Has(Column::kImagePath)) {
      row.image_path = failed;
    }
    if (columns.Has(Column::kGuiObjects)) {
      row.gui_objects = failed;
    }
    if (columns.Has(Column::kJob)) {
      row.in_job = failed;
    }
    if (columns.Has(Column::kPackage)) {
      row.package = failed;
    }
    if (columns.Has(Column::kProtection)) {
      row.protection = failed;
    }
    return;
  }
  OpenedProcess& process = **opened;
  Kept& kept = kept_[row.key];
  if (columns.Has(Column::kUser)) {
    row.user = User(process, kept);
  }
  if (columns.Has(Column::kImagePath)) {
    if (!kept.image_path) {
      kept.image_path = process.ImagePath();
    }
    row.image_path = kept.image_path;
  }
  if (columns.Has(Column::kGuiObjects)) {
    row.gui_objects = gui_->Counts(process.handle(), row.session_id);
  }
  if (columns.Has(Column::kJob)) {
    row.in_job = process.InJob();
  }
  if (columns.Has(Column::kPackage)) {
    if (!kept.package) {
      kept.package = process.PackageFullName();
    }
    row.package = kept.package;
  }
  if (columns.Has(Column::kProtection)) {
    if (!kept.protection) {
      kept.protection = process.Protection();
    }
    row.protection = kept.protection;
  }
}

Result<std::shared_ptr<const ProcessSnapshot>> ProcessSnapshotter::Take(
    ColumnSet columns, const std::stop_token& stop) {
  Result<RawProcesses> raw = processes_->Take(handles_);
  if (!raw) {
    return std::unexpected(raw.error());
  }
  auto snapshot = std::make_shared<ProcessSnapshot>();
  snapshot->taken = raw->taken;
  snapshot->rows = std::move(raw->rows);
  snapshot->rows.reserve(snapshot->rows.size() + 1);
  std::optional<ProcessKey> system;
  for (ProcessRow& row : snapshot->rows) {
    row.kind = KindOf(row.key.pid);
    if (row.key.pid == kSystemPid) {
      system = row.key;
    }
  }
  if (const Result<std::vector<native::ProcessorCounters>> processors = processors_->Counters()) {
    snapshot->rows.push_back(InterruptsRow(*processors, system));
  }
  std::ranges::sort(snapshot->rows, {}, &ProcessRow::key);
  LinkParents(snapshot->rows);
  if (previous_ && previous_times_) {
    FillDeltas(snapshot->rows, *previous_, *previous_times_, raw->system_times,
               raw->taken - previous_->taken);
  }

  if (columns.Has(Column::kServices)) {
    FillServices(snapshot->rows);
  }
  std::vector<ProcessKey> live;
  live.reserve(snapshot->rows.size());
  for (const ProcessRow& row : snapshot->rows) {
    live.push_back(row.key);
  }
  for (ProcessRow& row : snapshot->rows) {
    if (stop.stop_requested()) {
      return std::unexpected(Cancelled());
    }
    if (row.kind == RowKind::kProcess || row.kind == RowKind::kSystem) {
      FillColumns(row, columns);
    }
  }
  handles_.Retain(live);
  std::erase_if(
      kept_, [&live](const auto& entry) { return !std::ranges::binary_search(live, entry.first); });

  previous_ = snapshot;
  previous_times_ = raw->system_times;
  return snapshot;
}

}  // namespace qi::snapshot
