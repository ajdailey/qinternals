#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/common/process_key.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/native/services.h"
#include "qi/native/system_totals.h"
#include "qi/native/values.h"
#include "qi/snapshot/gui_resources.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

// The seams the snapshots read the system through. Each undocumented source has an Nt
// implementation and a replacement, chosen once from the probe report (Choose*): the process list
// falls back to Toolhelp32, the other sources to an Unavailable one that fails every call with
// ERROR_NOT_SUPPORTED and the probe's reason. Tests substitute fakes.

inline constexpr std::uint32_t kErrorNotSupported = 50;  // ERROR_NOT_SUPPORTED
inline constexpr std::uint32_t kErrorCancelled = 1223;   // ERROR_CANCELLED

class ProcessHandleCache;

// One read of the process list with the system times read right after it. `rows` carry what the
// list reads: key, name, parent PID, thread count and counters; kind, parent link, deltas and
// columns are the snapshotter's.
struct RawProcesses {
  std::vector<ProcessRow> rows;
  native::SystemTimes system_times;
  std::chrono::steady_clock::time_point taken;
  std::size_t buffer_bytes = 0;  // The class 5 buffer; 0 from Toolhelp32.
};

// The process list; `handles` is the snapshotter's handle cache, for a list that reads counters
// through a process handle. Take may run on several threads at once: the implementations keep no
// state of their own, and the cache is thread-safe.
class ProcessList {
 public:
  ProcessList() = default;
  ProcessList(const ProcessList&) = delete;
  ProcessList& operator=(const ProcessList&) = delete;
  ProcessList(ProcessList&&) = delete;
  ProcessList& operator=(ProcessList&&) = delete;
  virtual ~ProcessList() = default;

  [[nodiscard]] virtual Result<RawProcesses> Take(ProcessHandleCache& handles) = 0;
};

// The row of one class 5 record: every counter known.
[[nodiscard]] ProcessRow RowOfRecord(const native::SystemProcessRecord& record);

// NtQuerySystemInformation(SystemProcessInformation), then GetSystemTimes. `initial_buffer` is
// the first buffer size; a test passes 1 to force the growth path. Opens no process.
class NtProcessList final : public ProcessList {
 public:
  explicit NtProcessList(std::size_t initial_buffer = native::kDefaultProcessBuffer) noexcept
      : initial_buffer_(initial_buffer) {}
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& handles) override;

 private:
  std::size_t initial_buffer_;
};

using ToolhelpRead = std::function<Result<std::vector<native::ToolhelpProcess>>()>;

// The process list where the class 5 layout is unavailable: CreateToolhelp32Snapshot for PID,
// parent PID, image name and thread count, then each process through the handle cache
// (ProcessHandleCache::OpenByPid) for its create time and the documented per-process counters
// (GetProcessTimes, GetProcessMemoryInfo, GetProcessHandleCount, GetProcessIoCounters), then
// GetSystemTimes. A process that cannot be opened keeps create time 0 and no counters. A handle
// the cache held before the listing keeps its PID from reuse, so its listed entry is that process.
// A new open can name a process that reused the PID after the listing: when any open is new, a
// second listing is read while the handles are held, each newly opened row takes its PID's entry
// from it, and a PID it lacks (the process exited) is left out. PID 0's row is Idle: kernel time
// is GetSystemTimes' idle time. Private working set, virtual size, session and base priority are
// always nullopt. Tests substitute the read.
class ToolhelpProcessList final : public ProcessList {
 public:
  explicit ToolhelpProcessList(ToolhelpRead read = &native::ToolhelpProcesses)
      : read_(std::move(read)) {}
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& handles) override;

 private:
  ToolhelpRead read_;
};

// Per-processor counters for the Interrupts row and the per-CPU usage.
class ProcessorSource {
 public:
  ProcessorSource() = default;
  ProcessorSource(const ProcessorSource&) = delete;
  ProcessorSource& operator=(const ProcessorSource&) = delete;
  ProcessorSource(ProcessorSource&&) = delete;
  ProcessorSource& operator=(ProcessorSource&&) = delete;
  virtual ~ProcessorSource() = default;

  [[nodiscard]] virtual Result<std::vector<native::ProcessorCounters>> Counters() = 0;
};

class NtProcessorSource final : public ProcessorSource {
 public:
  [[nodiscard]] Result<std::vector<native::ProcessorCounters>> Counters() override;
};

class UnavailableProcessorSource final : public ProcessorSource {
 public:
  explicit UnavailableProcessorSource(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<std::vector<native::ProcessorCounters>> Counters() override;

 private:
  std::wstring reason_;
};

// System-wide I/O counters.
class SystemIoSource {
 public:
  SystemIoSource() = default;
  SystemIoSource(const SystemIoSource&) = delete;
  SystemIoSource& operator=(const SystemIoSource&) = delete;
  SystemIoSource(SystemIoSource&&) = delete;
  SystemIoSource& operator=(SystemIoSource&&) = delete;
  virtual ~SystemIoSource() = default;

  [[nodiscard]] virtual Result<native::IoCounters> Io() = 0;
};

class NtSystemIoSource final : public SystemIoSource {
 public:
  [[nodiscard]] Result<native::IoCounters> Io() override;
};

class UnavailableSystemIoSource final : public SystemIoSource {
 public:
  explicit UnavailableSystemIoSource(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<native::IoCounters> Io() override;

 private:
  std::wstring reason_;
};

// The physical disks' performance counters.
class DiskSource {
 public:
  DiskSource() = default;
  DiskSource(const DiskSource&) = delete;
  DiskSource& operator=(const DiskSource&) = delete;
  DiskSource(DiskSource&&) = delete;
  DiskSource& operator=(DiskSource&&) = delete;
  virtual ~DiskSource() = default;

  [[nodiscard]] virtual Result<std::vector<native::DiskReading>> Disks() = 0;
};

// native::DiskCounters. A failed read is logged at WARN, and the next successful one at INFO; the
// reads between them log nothing.
class NativeDiskSource final : public DiskSource {
 public:
  explicit NativeDiskSource(LogSink& log) : log_(log) {}
  [[nodiscard]] Result<std::vector<native::DiskReading>> Disks() override;

 private:
  LogSink& log_;
  native::DiskCounters counters_;
  bool failing_ = false;
};

class UnavailableDiskSource final : public DiskSource {
 public:
  explicit UnavailableDiskSource(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<std::vector<native::DiskReading>> Disks() override;

 private:
  std::wstring reason_;
};

// The network interfaces' octet counters.
class AdapterSource {
 public:
  AdapterSource() = default;
  AdapterSource(const AdapterSource&) = delete;
  AdapterSource& operator=(const AdapterSource&) = delete;
  AdapterSource(AdapterSource&&) = delete;
  AdapterSource& operator=(AdapterSource&&) = delete;
  virtual ~AdapterSource() = default;

  [[nodiscard]] virtual Result<std::vector<native::AdapterReading>> Adapters() = 0;
};

// native::ReadAdapters, about 4 ms a call: on a worker only. Logs as NativeDiskSource does.
class NativeAdapterSource final : public AdapterSource {
 public:
  explicit NativeAdapterSource(LogSink& log) : log_(log) {}
  [[nodiscard]] Result<std::vector<native::AdapterReading>> Adapters() override;

 private:
  LogSink& log_;
  bool failing_ = false;
};

class UnavailableAdapterSource final : public AdapterSource {
 public:
  explicit UnavailableAdapterSource(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<std::vector<native::AdapterReading>> Adapters() override;

 private:
  std::wstring reason_;
};

// The documented per-process counters of one process; a call that failed keeps its error.
struct ProcessCounters {
  Result<native::ProcessTimes> times;    // GetProcessTimes.
  Result<native::ProcessMemory> memory;  // GetProcessMemoryInfo.
  Result<std::uint32_t> handle_count;    // GetProcessHandleCount.
  Result<native::IoCounters> io;         // GetProcessIoCounters.
};

// An open process, as the handle cache holds it.
class OpenedProcess {
 public:
  OpenedProcess() = default;
  OpenedProcess(const OpenedProcess&) = delete;
  OpenedProcess& operator=(const OpenedProcess&) = delete;
  OpenedProcess(OpenedProcess&&) = delete;
  OpenedProcess& operator=(OpenedProcess&&) = delete;
  virtual ~OpenedProcess() = default;

  [[nodiscard]] virtual Result<std::uint64_t> CreateTime() = 0;
  [[nodiscard]] virtual Result<native::UserSid> User() = 0;
  [[nodiscard]] virtual ProcessCounters Counters() = 0;
  [[nodiscard]] virtual Result<std::wstring> ImagePath() = 0;
  [[nodiscard]] virtual Result<bool> InJob() = 0;
  [[nodiscard]] virtual Result<std::wstring> PackageFullName() = 0;
  [[nodiscard]] virtual Result<native::ProtectionLevel> Protection() = 0;
  // The process HANDLE, for GuiResources; valid while this object lives. Null from a fake.
  [[nodiscard]] virtual void* handle() const noexcept = 0;
};

// The GuiResources of a program without windows: fails every call with ERROR_NOT_SUPPORTED.
class UnavailableGuiResources final : public GuiResources {
 public:
  [[nodiscard]] Result<GuiObjectCounts> Counts(void* process,
                                               std::optional<std::uint32_t> session) override;
};

class ProcessOpener {
 public:
  ProcessOpener() = default;
  ProcessOpener(const ProcessOpener&) = delete;
  ProcessOpener& operator=(const ProcessOpener&) = delete;
  ProcessOpener(ProcessOpener&&) = delete;
  ProcessOpener& operator=(ProcessOpener&&) = delete;
  virtual ~ProcessOpener() = default;

  [[nodiscard]] virtual Result<std::unique_ptr<OpenedProcess>> Open(
      std::uint32_t pid, native::ProcessAccess access) = 0;
};

// OpenProcess through native::ProcessHandle.
class NativeProcessOpener final : public ProcessOpener {
 public:
  [[nodiscard]] Result<std::unique_ptr<OpenedProcess>> Open(std::uint32_t pid,
                                                            native::ProcessAccess access) override;
};

// The services with a process, read for the kServices column.
class ServiceList {
 public:
  ServiceList() = default;
  ServiceList(const ServiceList&) = delete;
  ServiceList& operator=(const ServiceList&) = delete;
  ServiceList(ServiceList&&) = delete;
  ServiceList& operator=(ServiceList&&) = delete;
  virtual ~ServiceList() = default;

  [[nodiscard]] virtual Result<std::vector<native::ServiceProcess>> Active() = 0;
};

// native::ActiveServices: a call to the service control manager, on the ambient worker.
class NativeServiceList final : public ServiceList {
 public:
  [[nodiscard]] Result<std::vector<native::ServiceProcess>> Active() override {
    return native::ActiveServices();
  }
};

// "DOMAIN\user" for a binary SID; can block on a domain controller.
using AccountLookup = std::function<Result<std::wstring>(std::span<const std::byte>)>;

// native::AccountNameOfSid.
[[nodiscard]] AccountLookup NativeAccountLookup();

// Nt sources where the probe report lists their interface available, Unavailable otherwise.
// ChooseProcessList takes ToolhelpProcessList in place of NtProcessList, appends "; process list
// from Toolhelp32" to the class 5 probe's reason (adding the probe's row when the report has
// none), and logs the choice at INFO.
[[nodiscard]] std::unique_ptr<ProcessList> ChooseProcessList(native::ProbeReport& report,
                                                             LogSink& log);
[[nodiscard]] std::unique_ptr<ProcessorSource> ChooseProcessorSource(
    const native::ProbeReport& report);
[[nodiscard]] std::unique_ptr<SystemIoSource> ChooseSystemIoSource(
    const native::ProbeReport& report);

}  // namespace qi::snapshot
