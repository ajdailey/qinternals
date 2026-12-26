#include "mock_processes.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/file_source.h"
#include "qi/native/files.h"
#include "qi/native/modules.h"
#include "qi/native/values.h"
#include "qi/snapshot/dotnet_detector.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"
#include "qi/workers/process_reads.h"

namespace qi::ui::test {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorInvalidParameter = 87;
constexpr std::uint64_t kSecond = 10'000'000;  // FILETIME units: one processor's second.
constexpr std::uint64_t kSystemCreate = 1;
constexpr double kPercent = 100.0;

[[nodiscard]] snapshot::ProcessRow RowOf(const MockProcess& process, std::uint64_t takes) {
  snapshot::ProcessRow row;
  row.key = process.key;
  row.name = process.name;
  row.parent_pid = process.parent;
  row.thread_count = 1;
  row.kernel_time = static_cast<std::uint64_t>(process.cpu_percent / kPercent *
                                               static_cast<double>(takes * kSecond));
  row.user_time = 0;
  row.suspended = process.suspended;
  row.private_bytes = process.private_bytes;
  row.working_set = 2 * process.private_bytes;
  row.io = native::IoCounters{.read_operations = 0,
                              .write_operations = 0,
                              .other_operations = 0,
                              .read_bytes = takes * process.io_per_second,
                              .write_bytes = 0,
                              .other_bytes = 0};
  return row;
}

class MockList final : public snapshot::ProcessList {
 public:
  explicit MockList(std::shared_ptr<MockSystem> system) : system_(std::move(system)) {}
  [[nodiscard]] Result<snapshot::RawProcesses> Take(
      snapshot::ProcessHandleCache& /*handles*/) override {
    const std::uint64_t takes = system_->CountTake();
    snapshot::RawProcesses raw;
    raw.system_times = {.idle = 0, .kernel = takes * kSecond, .user = 0};
    raw.taken = std::chrono::steady_clock::time_point(
        std::chrono::seconds(static_cast<std::int64_t>(takes)));
    raw.rows.push_back(RowOf(MockProcess{}, takes));  // PID 0: Idle.
    MockProcess system;
    system.key = {.pid = snapshot::kSystemPid, .create_time = kSystemCreate};
    system.name = L"System";
    raw.rows.push_back(RowOf(system, takes));
    for (const MockProcess& process : system_->processes()) {
      raw.rows.push_back(RowOf(process, takes));
    }
    return raw;
  }

 private:
  std::shared_ptr<MockSystem> system_;
};

class MockProcessors final : public snapshot::ProcessorSource {
 public:
  [[nodiscard]] Result<std::vector<native::ProcessorCounters>> Counters() override {
    return std::vector<native::ProcessorCounters>(1);
  }
};

// One disk: its query time advances a second a read, its idle time the system's idle share of it.
class MockDisks final : public snapshot::DiskSource {
 public:
  explicit MockDisks(std::shared_ptr<MockSystem> system) : system_(std::move(system)) {}
  [[nodiscard]] Result<std::vector<native::DiskReading>> Disks() override {
    constexpr auto kTicks = static_cast<std::int64_t>(kSecond);
    query_ += kTicks;
    idle_ += static_cast<std::int64_t>(system_->disk_idle() * static_cast<double>(kTicks));
    return std::vector<native::DiskReading>{
        {.id = L"mockdisk0", .idle_time = idle_, .query_time = query_}};
  }

 private:
  std::shared_ptr<MockSystem> system_;
  std::int64_t idle_ = 0;
  std::int64_t query_ = 0;
};

// One connected hardware adapter receiving 1 MB a read.
class MockAdapters final : public snapshot::AdapterSource {
 public:
  [[nodiscard]] Result<std::vector<native::AdapterReading>> Adapters() override {
    constexpr std::uint64_t kOctets = 1'000'000;
    received_ += kOctets;
    return std::vector<native::AdapterReading>{{.luid = 1,
                                                .in_octets = received_,
                                                .out_octets = 0,
                                                .type = kEthernetType,
                                                .up = true,
                                                .connected = true,
                                                .hardware = true,
                                                .filter = false}};
  }

 private:
  static constexpr std::uint32_t kEthernetType = 6;
  std::uint64_t received_ = 0;
};

class MockOpened final : public snapshot::OpenedProcess {
 public:
  explicit MockOpened(MockProcess process) : process_(std::move(process)) {}
  [[nodiscard]] Result<std::uint64_t> CreateTime() override { return process_.key.create_time; }
  [[nodiscard]] Result<native::UserSid> User() override {
    return native::UserSid{.binary = {std::byte{1}},
                           .text = std::wstring(process_.own ? kMockOwnSid : kMockOtherSid)};
  }
  [[nodiscard]] snapshot::ProcessCounters Counters() override {
    const auto error = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock counters"));
    return {.times = error, .memory = error, .handle_count = error, .io = error};
  }
  [[nodiscard]] Result<std::wstring> ImagePath() override { return process_.path; }
  [[nodiscard]] Result<bool> InJob() override { return process_.in_job; }
  [[nodiscard]] Result<std::wstring> PackageFullName() override { return process_.package; }
  [[nodiscard]] Result<native::ProtectionLevel> Protection() override {
    return process_.is_protected ? native::ProtectionLevel::kAntimalwareLight
                                 : native::ProtectionLevel::kNone;
  }
  [[nodiscard]] void* handle() const noexcept override { return nullptr; }

 private:
  MockProcess process_;
};

class MockOpener final : public snapshot::ProcessOpener {
 public:
  explicit MockOpener(std::shared_ptr<MockSystem> system) : system_(std::move(system)) {}
  [[nodiscard]] Result<std::unique_ptr<snapshot::OpenedProcess>> Open(
      std::uint32_t pid, native::ProcessAccess /*access*/) override {
    const std::vector<MockProcess> processes = system_->processes();
    const auto found = std::ranges::find_if(
        processes, [pid](const MockProcess& process) { return process.key.pid == pid; });
    if (found == processes.end()) {
      return std::unexpected(Error::Win32(
          pid == snapshot::kSystemPid ? kErrorAccessDenied : kErrorInvalidParameter, L"mock open"));
    }
    if (found->denied) {
      return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock open"));
    }
    return std::make_unique<MockOpened>(*found);
  }

 private:
  std::shared_ptr<MockSystem> system_;
};

class MockServices final : public snapshot::ServiceList {
 public:
  explicit MockServices(std::shared_ptr<MockSystem> system) : system_(std::move(system)) {}
  [[nodiscard]] Result<std::vector<native::ServiceProcess>> Active() override {
    std::vector<native::ServiceProcess> services;
    for (const MockProcess& process : system_->processes()) {
      if (!process.service.empty()) {
        services.push_back({.pid = process.key.pid, .name = process.service});
      }
    }
    return services;
  }

 private:
  std::shared_ptr<MockSystem> system_;
};

class MockGuiResources final : public snapshot::GuiResources {
 public:
  [[nodiscard]] Result<snapshot::GuiObjectCounts> Counts(
      void* /*process*/, std::optional<std::uint32_t> /*session*/) override {
    return snapshot::GuiObjectCounts{.gdi = kMockGdiObjects, .user = kMockUserObjects};
  }
};

// Lists coreclr.dll for a process whose `dot_net` is set.
class MockLoaderWalk final : public snapshot::LoaderWalk {
 public:
  explicit MockLoaderWalk(std::shared_ptr<MockSystem> system) : system_(std::move(system)) {}
  [[nodiscard]] native::LoaderLists Read(std::uint32_t pid,
                                         const std::stop_token& /*stop*/) override {
    const std::vector<MockProcess> processes = system_->processes();
    native::LoaderModuleList list;
    if (std::ranges::any_of(processes, [pid](const MockProcess& process) {
          return process.key.pid == pid && process.dot_net;
        })) {
      native::LoaderModule module;
      module.name = L"coreclr.dll";
      list.modules.push_back(std::move(module));
    }
    return {.native = std::move(list), .wow64 = std::nullopt};
  }

 private:
  std::shared_ptr<MockSystem> system_;
};

class MockExports final : public snapshot::ImageExports {
 public:
  [[nodiscard]] Result<native::FileStamp> Stamp(const std::wstring& /*path*/) override {
    return native::FileStamp{};
  }
  [[nodiscard]] Result<std::vector<std::string>> Names(const std::wstring& /*path*/) override {
    return std::vector<std::string>();
  }
};

}  // namespace

std::unique_ptr<snapshot::DotNetDetector> MockDotNet(const std::shared_ptr<MockSystem>& system) {
  return std::make_unique<snapshot::DotNetDetector>(
      snapshot::DotNetSources{.opener = std::make_unique<MockOpener>(system),
                              .loader = std::make_unique<MockLoaderWalk>(system),
                              .exports = std::make_unique<MockExports>()});
}

void MockSystem::Set(std::vector<MockProcess> processes) {
  const std::scoped_lock lock(mutex_);
  processes_ = std::move(processes);
}

std::vector<MockProcess> MockSystem::processes() {
  const std::scoped_lock lock(mutex_);
  return processes_;
}

void MockSystem::SetDiskIdle(double share) {
  const std::scoped_lock lock(mutex_);
  disk_idle_ = share;
}

double MockSystem::disk_idle() {
  const std::scoped_lock lock(mutex_);
  return disk_idle_;
}

std::uint64_t MockSystem::takes() {
  const std::scoped_lock lock(mutex_);
  return takes_;
}

std::uint64_t MockSystem::CountTake() {
  const std::scoped_lock lock(mutex_);
  return ++takes_;
}

std::function<std::optional<std::wstring>(const ProcessKey& process)> MockImages(
    std::shared_ptr<MockSystem> system) {
  return [system = std::move(system)](const ProcessKey& process) -> std::optional<std::wstring> {
    for (const MockProcess& mock : system->processes()) {
      if (mock.key == process && !mock.path.empty()) {
        return L"\\\\?\\" + mock.path;
      }
    }
    return std::nullopt;
  };
}

Result<std::wstring> SystemMappedPath(const ProcessKey& process, std::uint64_t base) {
  return enrich::SystemFiles(std::make_shared<workers::DirectProcessReads>())
      .MappedPath(process, base);
}

std::unique_ptr<history::AmbientRefresh> MockAmbient(workers::Workers& workers, LogSink& log,
                                                     const std::shared_ptr<MockSystem>& system) {
  return std::make_unique<history::AmbientRefresh>(
      workers, log,
      std::make_unique<snapshot::ProcessSnapshotter>(
          std::make_unique<MockList>(system), std::make_unique<MockProcessors>(),
          std::make_unique<MockOpener>(system),
          [](std::span<const std::byte> /*sid*/) -> Result<std::wstring> {
            return std::wstring(kMockUser);
          },
          std::make_unique<MockGuiResources>(), std::make_unique<MockServices>(system)),
      std::make_unique<snapshot::SystemSnapshotter>(
          std::make_unique<MockProcessors>(),
          std::make_unique<snapshot::UnavailableSystemIoSource>(L"mock"),
          std::make_unique<MockDisks>(system), std::make_unique<MockAdapters>()));
}

std::vector<MockProcess> ManyMockProcesses(std::size_t count, const std::wstring& path) {
  constexpr std::uint32_t kFirstPid = 1000;
  constexpr std::uint32_t kStep = 4;
  constexpr std::uint64_t kFirstCreate = 100;
  constexpr std::uint32_t kGroup = 10;
  constexpr std::uint64_t kBytes = 1'234'567;
  constexpr std::uint32_t kBusyEach = 7;
  constexpr std::uint32_t kJobEach = 3;
  constexpr double kBusyPercent = 0.05;
  std::vector<MockProcess> processes;
  processes.reserve(count);
  for (std::uint32_t i = 0; std::cmp_less(i, count); ++i) {
    const std::uint32_t pid = kFirstPid + (i * kStep);
    processes.push_back({.key = {.pid = pid, .create_time = kFirstCreate + i},
                         .name = std::format(L"mockproc{:04}.exe", i + 1),
                         // Under the process before it, so a group of ten nests nine deep.
                         .parent = i % kGroup == 0 ? 0 : pid - kStep,
                         .path = path,
                         .in_job = i % kJobEach == 0,
                         .package = {},
                         .service = {},
                         .cpu_percent = i % kBusyEach == 0 ? kBusyPercent : 0,
                         .private_bytes = (i + 1) * kBytes,
                         .io_per_second = i % kBusyEach == 1 ? (i + 1) * kBytes : 0});
  }
  return processes;
}

std::vector<MockProcess> OnePerCategory() {
  constexpr std::size_t kPlain = 8;
  constexpr std::size_t kPacked = 7;
  constexpr std::size_t kOwn = 6;
  constexpr std::size_t kDotNet = 5;
  std::vector<MockProcess> processes(kPlain + 1);
  for (std::uint32_t i = 0; MockProcess& process : processes) {
    process.key = {.pid = kCategoryPid + (4 * i), .create_time = kCategoryPid + i};
    ++i;
  }
  processes.at(0).name = L"mocksuspended.exe";
  processes.at(0).suspended = true;
  processes.at(1).name = L"mockprotected.exe";
  processes.at(1).is_protected = true;
  processes.at(2).name = L"mockpackaged.exe";
  processes.at(2).package = L"Mock.Package_1.0.0.0_x64__mock";
  processes.at(3).name = L"mockjob.exe";
  processes.at(3).in_job = true;
  processes.at(4).name = L"mockservice.exe";
  processes.at(4).service = L"mocksvc";
  processes.at(kDotNet).name = L"mockdotnet.exe";
  processes.at(kDotNet).dot_net = true;
  processes.at(kOwn).name = L"mockown.exe";
  processes.at(kOwn).own = true;
  processes.at(kPacked).name = L"mockpacked.exe";
  processes.at(kPacked).path = std::wstring(kPackedPath);
  processes.at(kPlain).name = L"mockplain.exe";
  return processes;
}

}  // namespace qi::ui::test
