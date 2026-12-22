// The GUI tests' process list: rows a test writes, taken by the real ambient refresh and
// snapshotter, so the Processes tab runs on its own services.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/history/ambient_refresh.h"
#include "qi/snapshot/dotnet_detector.h"
#include "qi/workers/workers.h"

namespace qi::ui::test {

inline constexpr std::uint32_t kMockGdiObjects = 33;
inline constexpr std::uint32_t kMockUserObjects = 44;
inline constexpr std::wstring_view kMockUser = L"MOCK\\operator";
// The token user of the program under test, and of the other processes.
inline constexpr std::wstring_view kMockOwnSid = L"S-1-5-21-0-0-0-2";
inline constexpr std::wstring_view kMockOtherSid = L"S-1-5-21-0-0-0-1";

struct MockProcess {
  ProcessKey key;
  std::wstring name;
  std::uint32_t parent = 0;
  // Its image path, of no file: without one the .NET check says the state was not read. No test's
  // filter matches it.
  std::wstring path = L"C:\\mock\\image.exe";
  bool denied = false;  // Every open fails with ERROR_ACCESS_DENIED.
  bool suspended = false;
  bool in_job = false;
  bool own = false;           // Its token user is kMockOwnSid.
  std::wstring package;       // Its package full name.
  bool is_protected = false;  // Protection level Antimalware-Light.
  std::wstring service;       // A service it hosts.
  bool dot_net = false;       // Its loader list holds coreclr.dll.
  double cpu_percent = 0;     // From the second snapshot on.
  std::uint64_t private_bytes = 0;
  std::uint64_t io_per_second = 0;
};

// The disk's idle share of each snapshot's second at first: an active time of 50%.
inline constexpr double kMockDiskIdle = 0.5;

// The processes the next snapshot lists, beside Idle (PID 0), System (PID 4) and the Interrupts
// row, and one disk and one hardware network adapter. One second passes between two snapshots.
// Thread-safe.
class MockSystem {
 public:
  void Set(std::vector<MockProcess> processes);
  [[nodiscard]] std::vector<MockProcess> processes();
  // The disk's idle share of the next snapshots' seconds, 0 to 1.
  void SetDiskIdle(double share);
  [[nodiscard]] double disk_idle();
  // Snapshots taken.
  [[nodiscard]] std::uint64_t takes();
  std::uint64_t CountTake();

 private:
  std::mutex mutex_;
  std::vector<MockProcess> processes_;
  std::uint64_t takes_ = 0;
  double disk_idle_ = kMockDiskIdle;
};

// An ambient refresh over `system`, its timer not started.
// The image path of each process of `system` as a file check opens it; nullopt for none.
[[nodiscard]] std::function<std::optional<std::wstring>(const ProcessKey& process)> MockImages(
    std::shared_ptr<MockSystem> system);

// The file mapped at `base` of a process of this system, as a file check opens it: the module
// searches of the GUI tests read this system's processes.
[[nodiscard]] Result<std::wstring> SystemMappedPath(const ProcessKey& process, std::uint64_t base);

[[nodiscard]] std::unique_ptr<history::AmbientRefresh> MockAmbient(
    workers::Workers& workers, LogSink& log, const std::shared_ptr<MockSystem>& system);

// The .NET check over `system`: `denied` refuses it.
[[nodiscard]] std::unique_ptr<snapshot::DotNetDetector> MockDotNet(
    const std::shared_ptr<MockSystem>& system);

// `count` processes of mixed depth: mockproc0001.exe and so on, each tenth a root, with CPU, sizes
// and I/O that differ, each third in a job, all with `path` as their image.
[[nodiscard]] std::vector<MockProcess> ManyMockProcesses(std::size_t count,
                                                         const std::wstring& path);

// The PID of OnePerCategory's first process; the others follow in steps of 4.
inline constexpr std::uint32_t kCategoryPid = 1000;
// The image path of OnePerCategory's mockpacked.exe, whose file a test gives a packer sign.
inline constexpr std::wstring_view kPackedPath = L"C:\\mock\\packed.exe";
// One process per category a snapshot can show at once, named after it (mockservice.exe), and
// mockplain.exe.
[[nodiscard]] std::vector<MockProcess> OnePerCategory();

}  // namespace qi::ui::test
