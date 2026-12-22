#include "qi/snapshot/sources.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "probe_choice.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/native/system_totals.h"
#include "qi/native/values.h"

namespace qi::snapshot {
namespace {

using detail::Unavailable;
using native::UnavailableReason;

constexpr std::wstring_view kComponent = L"snapshot";

class NativeOpenedProcess final : public OpenedProcess {
 public:
  explicit NativeOpenedProcess(native::ProcessHandle handle) : handle_(std::move(handle)) {}

  [[nodiscard]] Result<std::uint64_t> CreateTime() override {
    const Result<native::ProcessTimes> times = handle_.Times();
    if (!times) {
      return std::unexpected(times.error());
    }
    return times->create;
  }
  [[nodiscard]] Result<native::UserSid> User() override { return handle_.User(); }
  [[nodiscard]] ProcessCounters Counters() override {
    return ProcessCounters{.times = handle_.Times(),
                           .memory = handle_.Memory(),
                           .handle_count = handle_.HandleCount(),
                           .io = handle_.Io()};
  }
  [[nodiscard]] Result<std::wstring> ImagePath() override { return handle_.ImagePath(); }
  [[nodiscard]] Result<bool> InJob() override { return handle_.InJob(); }
  [[nodiscard]] Result<std::wstring> PackageFullName() override {
    return handle_.PackageFullName();
  }
  [[nodiscard]] Result<native::ProtectionLevel> Protection() override {
    return handle_.Protection();
  }
  [[nodiscard]] void* handle() const noexcept override { return handle_.get(); }

 private:
  native::ProcessHandle handle_;
};

// Logs `result`'s failure at WARN when the source was not failing, and its success at INFO when
// it was; `failing` holds the state between calls.
template <typename T>
void LogChange(LogSink& log, bool& failing, const Result<T>& result, std::wstring_view what) {
  if (result.has_value() == !failing) {
    return;
  }
  failing = !result.has_value();
  const LogLevel level = failing ? LogLevel::kWarn : LogLevel::kInfo;
  if (log.Enabled(level)) {
    log.Write(level, kComponent,
              failing ? std::format(L"{}: {}", what, result.error().ToString())
                      : std::format(L"{}: read again", what));
  }
}

}  // namespace

namespace detail {

Error Unavailable(std::wstring_view what, std::wstring_view reason) {
  return Error::Win32(kErrorNotSupported,
                      std::format(L"{}: unavailable on this Windows build: {}", what, reason));
}

}  // namespace detail

ProcessRow RowOfRecord(const native::SystemProcessRecord& record) {
  ProcessRow row;
  row.key = ProcessKey{.pid = record.pid, .create_time = record.create_time};
  row.name = record.name;
  row.parent_pid = record.parent_pid;
  row.thread_count = record.thread_count;
  row.session_id = record.session_id;
  row.handle_count = record.handle_count;
  row.base_priority = record.base_priority;
  row.kernel_time = record.kernel_time;
  row.user_time = record.user_time;
  row.page_faults = record.page_faults;
  row.working_set = record.working_set;
  row.peak_working_set = record.peak_working_set;
  row.private_working_set = record.private_working_set;
  row.private_bytes = record.private_bytes;
  row.virtual_size = record.virtual_size;
  row.io = record.io;
  row.suspended = record.suspended;
  return row;
}

Result<RawProcesses> NtProcessList::Take(ProcessHandleCache& /*handles*/) {
  Result<native::SystemProcessList> list = native::QuerySystemProcesses(initial_buffer_);
  if (!list) {
    return std::unexpected(list.error());
  }
  const Result<native::SystemTimes> times = native::QuerySystemTimes();
  if (!times) {
    return std::unexpected(times.error());
  }
  RawProcesses raw{.rows = {},
                   .system_times = *times,
                   .taken = std::chrono::steady_clock::now(),
                   .buffer_bytes = list->buffer_bytes};
  raw.rows.reserve(list->records.size());
  for (const native::SystemProcessRecord& record : list->records) {
    raw.rows.push_back(RowOfRecord(record));
  }
  return raw;
}

Result<std::vector<native::ProcessorCounters>> NtProcessorSource::Counters() {
  return native::QueryProcessorCounters();
}

Result<std::vector<native::ProcessorCounters>> UnavailableProcessorSource::Counters() {
  return std::unexpected(Unavailable(L"processor counters", reason_));
}

Result<native::IoCounters> NtSystemIoSource::Io() { return native::QuerySystemIo(); }

Result<native::IoCounters> UnavailableSystemIoSource::Io() {
  return std::unexpected(Unavailable(L"system I/O counters", reason_));
}

Result<std::vector<native::DiskReading>> NativeDiskSource::Disks() {
  Result<std::vector<native::DiskReading>> disks = counters_.Read(std::chrono::steady_clock::now());
  LogChange(log_, failing_, disks, L"disk counters");
  return disks;
}

Result<std::vector<native::DiskReading>> UnavailableDiskSource::Disks() {
  return std::unexpected(Unavailable(L"disk counters", reason_));
}

Result<std::vector<native::AdapterReading>> NativeAdapterSource::Adapters() {
  Result<std::vector<native::AdapterReading>> adapters = native::ReadAdapters();
  LogChange(log_, failing_, adapters, L"network interface counters");
  return adapters;
}

Result<std::vector<native::AdapterReading>> UnavailableAdapterSource::Adapters() {
  return std::unexpected(Unavailable(L"network interface counters", reason_));
}

Result<GuiObjectCounts> UnavailableGuiResources::Counts(void* /*process*/,
                                                        std::optional<std::uint32_t> /*session*/) {
  return std::unexpected(
      Error::Win32(kErrorNotSupported, L"GDI and USER object counts: unavailable in this program"));
}

Result<std::unique_ptr<OpenedProcess>> NativeProcessOpener::Open(std::uint32_t pid,
                                                                 native::ProcessAccess access) {
  Result<native::ProcessHandle> handle = native::ProcessHandle::Open(pid, access);
  if (!handle) {
    return std::unexpected(handle.error());
  }
  return std::make_unique<NativeOpenedProcess>(std::move(*handle));
}

AccountLookup NativeAccountLookup() { return &native::AccountNameOfSid; }

std::unique_ptr<ProcessList> ChooseProcessList(native::ProbeReport& report, LogSink& log) {
  const std::optional<std::wstring> reason = UnavailableReason(report, native::kSystemProcessProbe);
  if (!reason) {
    return std::make_unique<NtProcessList>();
  }
  constexpr std::wstring_view kChoice = L"; process list from Toolhelp32";
  const auto found = std::ranges::find(report.results, native::kSystemProcessProbe,
                                       &native::ProbeResult::interface_name);
  if (found != report.results.end()) {
    found->reason.append(kChoice);
  } else {
    report.results.push_back(
        native::ProbeResult{.interface_name = std::wstring(native::kSystemProcessProbe),
                            .status = native::ProbeStatus::kUnavailable,
                            .reason = *reason + std::wstring(kChoice)});
  }
  if (log.Enabled(LogLevel::kInfo)) {
    log.Write(LogLevel::kInfo, kComponent,
              std::format(L"process list from Toolhelp32: the class 5 layout is unavailable: {}",
                          *reason));
  }
  return std::make_unique<ToolhelpProcessList>();
}

std::unique_ptr<ProcessorSource> ChooseProcessorSource(const native::ProbeReport& report) {
  if (std::optional<std::wstring> reason =
          UnavailableReason(report, native::kProcessorCountersProbe)) {
    return std::make_unique<UnavailableProcessorSource>(std::move(*reason));
  }
  return std::make_unique<NtProcessorSource>();
}

std::unique_ptr<SystemIoSource> ChooseSystemIoSource(const native::ProbeReport& report) {
  if (std::optional<std::wstring> reason =
          UnavailableReason(report, native::kSystemPerformanceProbe)) {
    return std::make_unique<UnavailableSystemIoSource>(std::move(*reason));
  }
  return std::make_unique<NtSystemIoSource>();
}

}  // namespace qi::snapshot
