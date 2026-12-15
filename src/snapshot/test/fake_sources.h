// Fake process opens for the handle cache, the snapshotter and the Toolhelp32 list.

#pragma once

#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/processes.h"
#include "qi/native/services.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {

inline constexpr std::uint32_t kErrorAccessDenied = 5;
inline constexpr std::uint32_t kMockPid = 100;
inline constexpr std::uint32_t kOtherPid = 200;
inline constexpr std::uint64_t kFirstCreate = 1000;
inline constexpr std::uint64_t kSecondCreate = 2000;
inline constexpr std::uint64_t kPageBytes = 4096;
inline constexpr std::uint32_t kFakeHandles = 7;
inline constexpr std::uint32_t kFakeGdiObjects = 9;

// What the fake opener's processes are: create time and user, by PID.
struct FakeSystem {
  std::map<std::uint32_t, std::uint64_t> create_times;
  std::map<std::uint32_t, std::uint32_t> denied;  // PID -> error code.
  std::size_t opens = 0;
  std::size_t path_reads = 0;
  std::size_t job_reads = 0;
  std::size_t package_reads = 0;
  std::size_t protection_reads = 0;
  std::size_t service_reads = 0;
  std::size_t open_handles = 0;
};

class FakeProcess final : public OpenedProcess {
 public:
  FakeProcess(std::shared_ptr<FakeSystem> system, std::uint32_t pid)
      : system_(std::move(system)), pid_(pid) {
    ++system_->open_handles;
  }
  FakeProcess(const FakeProcess&) = delete;
  FakeProcess& operator=(const FakeProcess&) = delete;
  FakeProcess(FakeProcess&&) = delete;
  FakeProcess& operator=(FakeProcess&&) = delete;
  ~FakeProcess() override { --system_->open_handles; }

  [[nodiscard]] Result<std::uint64_t> CreateTime() override {
    return system_->create_times.at(pid_);
  }
  [[nodiscard]] Result<native::UserSid> User() override {
    return native::UserSid{.binary = {std::byte{1}},
                           .text = L"S-1-5-21-0-0-0-" + std::to_wstring(pid_)};
  }
  // Counters derived from the PID: kernel time and read bytes equal it, working set is
  // kPageBytes times it, kFakeHandles handles.
  [[nodiscard]] ProcessCounters Counters() override {
    return ProcessCounters{
        .times =
            native::ProcessTimes{
                .create = system_->create_times.at(pid_), .exit = 0, .kernel = pid_, .user = 0},
        .memory = native::ProcessMemory{.page_faults = 0,
                                        .working_set = kPageBytes * pid_,
                                        .peak_working_set = kPageBytes * pid_,
                                        .private_bytes = kPageBytes * pid_,
                                        .pagefile_usage = kPageBytes * pid_},
        .handle_count = kFakeHandles,
        .io = native::IoCounters{.read_operations = 0,
                                 .write_operations = 0,
                                 .other_operations = 0,
                                 .read_bytes = pid_,
                                 .write_bytes = 0,
                                 .other_bytes = 0}};
  }

  [[nodiscard]] Result<std::wstring> ImagePath() override {
    ++system_->path_reads;
    return std::format(L"C:\\mock\\{}.exe", pid_);
  }
  [[nodiscard]] Result<bool> InJob() override {
    ++system_->job_reads;
    return true;
  }
  [[nodiscard]] Result<std::wstring> PackageFullName() override {
    ++system_->package_reads;
    return std::wstring(L"Mock.Package_1.0.0.0_x64__mock");
  }
  [[nodiscard]] Result<native::ProtectionLevel> Protection() override {
    ++system_->protection_reads;
    return native::ProtectionLevel::kAntimalwareLight;
  }
  [[nodiscard]] void* handle() const noexcept override { return nullptr; }

 private:
  std::shared_ptr<FakeSystem> system_;
  std::uint32_t pid_;
};

// kFakeGdiObjects GDI objects, and the calls made so far as USER objects.
class FakeGuiResources final : public GuiResources {
 public:
  explicit FakeGuiResources(std::shared_ptr<std::uint32_t> calls) : calls_(std::move(calls)) {}
  [[nodiscard]] Result<GuiObjectCounts> Counts(void* /*process*/,
                                               std::optional<std::uint32_t> /*session*/) override {
    return GuiObjectCounts{.gdi = kFakeGdiObjects, .user = ++*calls_};
  }

 private:
  std::shared_ptr<std::uint32_t> calls_;
};

// Two services in kMockPid's process; counts its reads.
class FakeServices final : public ServiceList {
 public:
  explicit FakeServices(std::shared_ptr<FakeSystem> system) : system_(std::move(system)) {}
  [[nodiscard]] Result<std::vector<native::ServiceProcess>> Active() override {
    ++system_->service_reads;
    return std::vector<native::ServiceProcess>{{.pid = kMockPid, .name = L"mocksvc2"},
                                               {.pid = kMockPid, .name = L"mocksvc1"}};
  }

 private:
  std::shared_ptr<FakeSystem> system_;
};

class FakeOpener final : public ProcessOpener {
 public:
  explicit FakeOpener(std::shared_ptr<FakeSystem> system) : system_(std::move(system)) {}

  [[nodiscard]] Result<std::unique_ptr<OpenedProcess>> Open(
      std::uint32_t pid, native::ProcessAccess /*access*/) override {
    ++system_->opens;
    if (const auto denied = system_->denied.find(pid); denied != system_->denied.end()) {
      return std::unexpected(Error::Win32(denied->second, L"OpenProcess"));
    }
    return std::make_unique<FakeProcess>(system_, pid);
  }

 private:
  std::shared_ptr<FakeSystem> system_;
};

// A process list that returns `rows` on every Take.
class ListedProcesses final : public ProcessList {
 public:
  explicit ListedProcesses(std::vector<ProcessRow> rows) : rows_(std::move(rows)) {}
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& /*handles*/) override {
    return RawProcesses{.rows = rows_, .system_times = {}, .taken = {}, .buffer_bytes = 0};
  }

 private:
  std::vector<ProcessRow> rows_;
};

}  // namespace qi::snapshot
