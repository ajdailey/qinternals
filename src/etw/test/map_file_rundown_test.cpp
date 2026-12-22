// The map-file rundown without a session: the collector names each MapFileDCStart view by the name
// event of its file key and counts payloads it cannot read; MapFileRundown runs one rundown at a
// time, a caller arriving during a run shares its result, a later caller starts a new one, and a
// waiting caller's stop ends its wait.

#include "qi/etw/map_file_rundown.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string_view>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

constexpr std::chrono::seconds kBound{5};
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint64_t kNamedKey = 0xA030;
constexpr std::uint64_t kNamelessKey = 0xA040;
constexpr std::uint64_t kLowBase = 0x7FFE0000;
constexpr std::uint64_t kHighBase = 0x7FFF0000;
constexpr std::uint64_t kOtherBase = 0x1000;

constexpr std::uint64_t kViewSize = 0x10000;
constexpr std::size_t kFailed = 99;  // A result size no run gives.
constexpr std::size_t kCharBytes = 2;
constexpr unsigned kByteBits = 8;
constexpr std::uint64_t kLowByte = 0xFF;

// `value` as `Size` little-endian bytes.
template <std::size_t Size>
void Append(std::vector<std::byte>& bytes, std::uint64_t value) {
  for (std::size_t i = 0; i < Size; ++i) {
    bytes.push_back(static_cast<std::byte>((value >> (kByteBits * i)) & kLowByte));
  }
}

struct View {
  std::uint64_t base;
  std::uint64_t key;
};

// A view of System (PID 4).
[[nodiscard]] std::vector<std::byte> MapPayload(const View& view) {
  std::vector<std::byte> bytes;
  for (const std::uint64_t value :
       {view.base, view.key, std::uint64_t{0}, kViewSize, std::uint64_t{0}}) {
    Append<sizeof(std::uint64_t)>(bytes, value);
  }
  Append<sizeof(std::uint32_t)>(bytes, 4);
  return bytes;
}

[[nodiscard]] std::vector<std::byte> NamePayload(std::uint64_t key, std::wstring_view name) {
  std::vector<std::byte> bytes;
  Append<sizeof(std::uint64_t)>(bytes, key);
  for (const wchar_t c : name) {
    Append<kCharBytes>(bytes, static_cast<std::uint16_t>(c));
  }
  Append<kCharBytes>(bytes, 0);
  return bytes;
}

[[nodiscard]] native::EtwEvent FileIo(std::uint8_t opcode, const std::vector<std::byte>& payload) {
  native::EtwEvent event;
  event.provider = kFileIoClass;
  event.opcode = opcode;
  event.payload = payload;
  return event;
}

TEST(RundownCollectorTest, ViewsAreNamedByTheirFileKeysNameEvent) {
  RundownCollector collector;
  const std::vector<std::byte> named = MapPayload({.base = kLowBase, .key = kNamedKey});
  const std::vector<std::byte> nameless = MapPayload({.base = kHighBase, .key = kNamelessKey});
  const std::vector<std::byte> later_map = MapPayload({.base = kOtherBase, .key = kNamedKey});
  const std::vector<std::byte> name = NamePayload(kNamedKey, L"\\Device\\HarddiskVolume9\\v.dll");
  const std::vector<std::byte> cut(sizeof(std::uint64_t) - 1);  // Neither event reads.
  collector.Add(FileIo(file_io::kMapFileRundownStart, named));
  collector.Add(FileIo(file_io::kMapFileRundownStart, nameless));
  collector.Add(FileIo(file_io::kMapFile, later_map));            // Not the rundown's.
  collector.Add(FileIo(file_io::kMapFileRundownEnd, later_map));  // Not the start's.
  collector.Add(FileIo(file_io::kFileRundown, name));
  collector.Add(FileIo(file_io::kMapFileRundownStart, cut));
  collector.Add(FileIo(file_io::kName, cut));
  native::EtwEvent other = FileIo(file_io::kMapFileRundownStart, named);
  other.provider = kProcessClass;
  collector.Add(other);

  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 2U);
  EXPECT_EQ(views.at(0), (MappedView{.pid = 4,
                                     .base = kLowBase,
                                     .size = kViewSize,
                                     .nt_path = L"\\Device\\HarddiskVolume9\\v.dll"}));
  EXPECT_TRUE(views.at(1).nt_path.empty());
  EXPECT_EQ(collector.failures(), 2U);
}

// A run that blocks until released and returns one view per run so far.
struct HeldRun {
  std::mutex mutex;
  std::condition_variable changed;
  bool released = false;
  int runs = 0;

  [[nodiscard]] MapFileRundown::Run Function() {
    return [this](const std::stop_token& /*stop*/) -> Result<std::vector<MappedView>> {
      std::unique_lock lock(mutex);
      const int run = ++runs;
      changed.notify_all();
      changed.wait(lock, [this] { return released; });
      return std::vector<MappedView>(static_cast<std::size_t>(run));
    };
  }
  void WaitRunning(int count) {
    std::unique_lock lock(mutex);
    changed.wait_for(lock, kBound, [this, count] { return runs >= count; });
  }
  void Release() {
    const std::scoped_lock lock(mutex);
    released = true;
    changed.notify_all();
  }
};

void WaitForWaiter(MapFileRundown& rundown) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (rundown.waiting() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(rundown.waiting(), 1U);
}

TEST(MapFileRundownTest, ACallerDuringARunSharesItAndALaterOneStartsAnother) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  std::atomic<std::size_t> first{0};
  std::atomic<std::size_t> second{0};
  {
    workers::Workers workers({}, log);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"first", [&](const std::stop_token& s) {
      const Result<std::vector<MappedView>> views = rundown.Views(s);
      first.store(views ? views->size() : kFailed);
    }));
    held.WaitRunning(1);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"second", [&](const std::stop_token& s) {
      const Result<std::vector<MappedView>> views = rundown.Views(s);
      second.store(views ? views->size() : kFailed);
    }));
    WaitForWaiter(rundown);
    held.Release();
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while ((first.load() == 0 || second.load() == 0) &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(first.load(), 1U);
  EXPECT_EQ(second.load(), 1U);
  EXPECT_EQ(held.runs, 1);
  const Result<std::vector<MappedView>> later = rundown.Views(std::stop_token());
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->size(), 2U);
  EXPECT_EQ(held.runs, 2);
}

TEST(MapFileRundownTest, AWaitingCallersStopEndsItsWait) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  workers::Workers workers({}, log);
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"runner", [&](const std::stop_token& s) {
    const Result<std::vector<MappedView>> views = rundown.Views(s);
    EXPECT_TRUE(views.has_value());
  }));
  held.WaitRunning(1);
  std::stop_source stop;
  std::atomic<std::uint32_t> code{0};
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"waiter", [&](const std::stop_token&) {
    const Result<std::vector<MappedView>> views = rundown.Views(stop.get_token());
    code.store(views ? 0U : views.error().code());
  }));
  WaitForWaiter(rundown);
  stop.request_stop();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (code.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(code.load(), kErrorCancelled);
  held.Release();
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::etw
