// Admin lane: needs an elevated token. Both capture sessions on this system: a file write under a
// scoped temp directory, a value set under the test's own HKCU key, a child process and loopback
// UDP each reach the channels, file and registry records with stacks; the open-handle snapshot
// names a file and a key opened before the start; no QInternals- session of this process is left
// after Stop, the destructor, the shutdown, or a quit while a start holds the session lock. Every
// test ends with no qi- thread after the shutdown. Three captures, the second a restart of the
// first's object, each leave no consumer thread; the handles the first one leaves are printed by
// type, and the second and third leave none.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "handle_types.h"
#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/consumer.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/probes.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/terminable.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using std::chrono::milliseconds;
using test::HandleChanges;
using test::HandlesByType;

constexpr milliseconds kBound{30000};
constexpr milliseconds kPoll{50};
constexpr milliseconds kChildJoinBound{500};
constexpr milliseconds kHold{5000};
constexpr milliseconds kChildBound{60000};
constexpr ChannelLimits kTestChannel{
    .records = std::size_t{1} << 16, .bytes = std::size_t{16} << 20, .max_record_bytes = 1U << 17};

[[nodiscard]] std::vector<std::wstring> OwnSessions() {
  const Result<ProcessKey> self = etw::ThisProcessKey();
  const Result<std::vector<std::wstring>> names = native::ListSessionNames();
  EXPECT_TRUE(self.has_value() && names.has_value());
  std::vector<std::wstring> own;
  if (self && names) {
    for (const std::wstring& kind : {std::wstring(L"capture"), std::wstring(L"kernel")}) {
      if (std::ranges::contains(*names, etw::SessionName(kind, *self))) {
        own.push_back(etw::SessionName(kind, *self));
      }
    }
  }
  return own;
}

// Polls until this process has no capture session, or the bound passes.
[[nodiscard]] bool NoOwnSessionAfter(milliseconds bound) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  while (!OwnSessions().empty() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  return OwnSessions().empty();
}

[[nodiscard]] CaptureOptions TestOptions() {
  CaptureOptions options;
  options.manifest_channel = kTestChannel;
  options.kernel_channel = kTestChannel;
  return options;
}

// HKCU\Software\QInternalsTest\<random>, deleted with its values when destroyed.
class ScopedTestKey {
 public:
  ScopedTestKey()
      : path_(std::format(L"Software\\QInternalsTest\\capture-{}", std::random_device()())) {
    EXPECT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, path_.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE,
                              nullptr, key_.put(), nullptr),
              ERROR_SUCCESS);
  }
  ScopedTestKey(const ScopedTestKey&) = delete;
  ScopedTestKey& operator=(const ScopedTestKey&) = delete;
  ScopedTestKey(ScopedTestKey&&) = delete;
  ScopedTestKey& operator=(ScopedTestKey&&) = delete;
  ~ScopedTestKey() {
    key_.reset();
    static_cast<void>(RegDeleteTreeW(HKEY_CURRENT_USER, path_.c_str()));
  }

  void SetValue(DWORD value) const {
    const auto bytes = std::bit_cast<std::array<BYTE, sizeof(DWORD)>>(value);
    EXPECT_EQ(RegSetValueExW(key_.get(), L"MockValue", 0, REG_DWORD, bytes.data(),
                             static_cast<DWORD>(bytes.size())),
              ERROR_SUCCESS);
  }
  [[nodiscard]] HKEY get() const noexcept { return key_.get(); }

 private:
  std::wstring path_;
  wil::unique_hkey key_;
};

// What the test drain saw of one source.
struct Seen {
  bool file = false;
  bool file_stack = false;
  bool registry = false;
  bool registry_stack = false;
  bool process = false;
  bool network = false;
  bool kernel = false;
};

class IgnoringSink final : public native::EtwEventSink {
 public:
  void OnEvent(const native::EtwEvent& /*event*/) noexcept override {}
};

class CaptureAdminTest : public ::testing::Test {
 public:
  void TearDown() override {
    workers_.Shutdown(workers::Trigger::kRunEnd);
    EXPECT_TRUE(NoOwnSessionAfter(kBound));
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  }

  [[nodiscard]] std::unique_ptr<CaptureSessions> Sessions() {
    return std::make_unique<CaptureSessions>(
        workers_, log_,
        MakeSystemCaptureBackend(MakeSystemOpenObjects(names_, native::RunProbes(), log_)));
  }

  // Drains both channels into `seen` until `done` or the bound passes.
  template <typename Done>
  void Drain(CaptureSessions& sessions, Seen& seen, std::uint32_t child, const Done& done) {
    const auto self = static_cast<std::uint32_t>(GetCurrentProcessId());
    const std::shared_ptr<RecordChannel> manifest = sessions.manifest_channel();
    const std::shared_ptr<RecordChannel> kernel = sessions.kernel_channel();
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      while (manifest->TryPop([&](const RawRecord& record, const PartReader& /*parts*/) {
        const bool stack = record.stack_frame_bytes != 0;
        if (record.source == Source::kFile && record.pid == self) {
          seen.file = true;
          seen.file_stack = seen.file_stack || stack;
        } else if (record.source == Source::kRegistry && record.pid == self) {
          seen.registry = true;
          seen.registry_stack = seen.registry_stack || stack;
        } else if (record.operation == Operation::kProcessStart && record.pid == child) {
          seen.process = true;
        } else if (record.source == Source::kNetwork && record.pid == self) {
          seen.network = true;
        }
      })) {
      }
      while (kernel->TryPop([&](const RawRecord& record, const PartReader& /*parts*/) {
        seen.kernel = seen.kernel ||
                      (record.operation == Operation::kKernelProcessStart && record.pid == child);
      })) {
      }
      std::this_thread::sleep_for(kPoll);
    }
  }

  // What the process keeps from its first use of each part a capture run uses, without a capture:
  // two sockets, a child process, the open-handle snapshot, and an ETW session with its consumer.
  void WarmUp() {
    const Result<native::testing::LoopbackSocket> receiver =
        native::testing::LoopbackSocket::BindUdp(false);
    const Result<native::testing::LoopbackSocket> sender =
        native::testing::LoopbackSocket::BindUdp(false);
    EXPECT_TRUE(receiver.has_value() && sender.has_value());
    EXPECT_TRUE(test_support::SuspendedChild().started());
    static_cast<void>(MakeSystemOpenObjects(names_, native::RunProbes(), log_)->Read({}));
    etw::SessionSpec spec = etw::KernelNetworkSession();
    spec.kind = L"warmup";
    const std::unique_ptr<etw::SessionBackend> backend = etw::MakeSystemSessionBackend();
    Result<std::unique_ptr<etw::TraceSession>> session = backend->Start(spec);
    ASSERT_TRUE(session.has_value()) << session.error().ToString();
    Result<std::shared_ptr<etw::TraceSource>> source =
        (*session)->Open(std::make_shared<IgnoringSink>());
    ASSERT_TRUE(source.has_value()) << source.error().ToString();
    const Result<etw::Consumer> consumer = etw::Consumer::Start(
        workers_, spec.kind, *std::move(source), [](const Error& /*error*/) {});
    ASSERT_TRUE(consumer.has_value()) << consumer.error().ToString();
    EXPECT_TRUE((*session)->EnableProviders().has_value());
    EXPECT_TRUE((*session)->Stop().has_value());
    EXPECT_TRUE(consumer->WaitEnded(kBound));
  }

  // Starts a capture, has each source deliver a record, and stops it.
  void DeliverEachSource(CaptureSessions& sessions) {
    const Result<void> started = sessions.Start(TestOptions(), std::stop_token());
    ASSERT_TRUE(started.has_value()) << started.error().ToString();
    EXPECT_EQ(OwnSessions().size(), 2U);
    const test_support::ScopedTempDir directory;
    const ScopedTestKey key;
    Result<native::testing::LoopbackSocket> receiver =
        native::testing::LoopbackSocket::BindUdp(false);
    Result<native::testing::LoopbackSocket> sender =
        native::testing::LoopbackSocket::BindUdp(false);
    ASSERT_TRUE(receiver.has_value() && sender.has_value());
    test_support::SuspendedChild child;
    ASSERT_TRUE(child.started());
    Seen seen;
    const auto done = [&seen] {
      return seen.file && seen.file_stack && seen.registry && seen.registry_stack && seen.process &&
             seen.network && seen.kernel;
    };
    int round = 0;
    Drain(sessions, seen, child.id(), [&] {
      std::ofstream(directory.path() / std::format(L"mock-{}.txt", round)) << "mock";
      key.SetValue(static_cast<DWORD>(round));
      const std::vector<std::byte> datagram(100, std::byte{1});
      const Result<void> sent = sender->SendTo(*receiver, datagram);
      const Result<std::size_t> received = receiver->ReceiveFrom(datagram.size());
      EXPECT_TRUE(sent.has_value() && received.has_value());
      ++round;
      return done();
    });
    EXPECT_TRUE(seen.file);
    EXPECT_TRUE(seen.file_stack);
    EXPECT_TRUE(seen.registry);
    EXPECT_TRUE(seen.registry_stack);
    EXPECT_TRUE(seen.process);
    EXPECT_TRUE(seen.network);
    EXPECT_TRUE(seen.kernel);
    EXPECT_EQ(sessions.state(), CaptureState::kRunning);
    const LossCounts losses = sessions.PollLosses();
    EXPECT_EQ(losses.decoder_threw, 0U);
    EXPECT_TRUE(sessions.Stop());
    EXPECT_TRUE(NoOwnSessionAfter(kBound));
  }

  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  workers::TerminableWorker& names_ = workers_.Terminable(L"names");
};

// The qi- threads once none is a consumer (empty), or every qi- thread when the bound passes
// first. The qi-names worker stays until the shutdown.
[[nodiscard]] std::vector<std::wstring> ConsumersLeft() {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  for (;;) {
    std::vector<std::wstring> threads = test_support::QiThreadNames();
    if (std::ranges::none_of(
            threads, [](const std::wstring& name) { return name.starts_with(L"qi-etw-"); })) {
      return {};
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return threads;
    }
    std::this_thread::sleep_for(kPoll);
  }
}

// The first capture's handles are printed, not asserted: their cause is not known. A leak per
// capture shows in the second, a restart of the same object, and in the third, a new one.
TEST_F(CaptureAdminTest, EachCaptureDeliversEverySourceAndLaterOnesLeaveNoHandle) {
  WarmUp();
  EXPECT_EQ(ConsumersLeft(), std::vector<std::wstring>{});
  std::unique_ptr<CaptureSessions> first;
  std::map<std::wstring, std::int64_t> before = HandlesByType();
  {
    const test_support::HandleCountGuard handles;
    first = Sessions();
    DeliverEachSource(*first);
    EXPECT_EQ(ConsumersLeft(), std::vector<std::wstring>{});
    const std::int64_t delta = handles.Delta().value_or(0);
    RecordProperty("first_capture_handles", static_cast<int>(delta));
    std::fputws(std::format(L"first capture: {:+} handles by count, by type: {}\n", delta,
                            HandleChanges(before))
                    .c_str(),
                stderr);
    std::fflush(stderr);
  }
  before = HandlesByType();
  {
    const test_support::HandleCountGuard handles;
    DeliverEachSource(*first);
    EXPECT_EQ(ConsumersLeft(), std::vector<std::wstring>{});
    EXPECT_EQ(handles.Delta(), std::optional<std::int64_t>(0))
        << "restart, by type: " << HandleChanges(before);
  }
  before = HandlesByType();
  {
    const test_support::HandleCountGuard handles;
    DeliverEachSource(*Sessions());
    EXPECT_EQ(ConsumersLeft(), std::vector<std::wstring>{});
    EXPECT_EQ(handles.Delta(), std::optional<std::int64_t>(0))
        << "new object, by type: " << HandleChanges(before);
  }
}

// The object address of this process's handle `handle`, from the handle table.
[[nodiscard]] std::uint64_t ObjectOf(HANDLE handle) {
  const auto value = static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(handle));
  for (const snapshot::HandleRow& row : test::OwnHandles()) {
    if (row.handle == value) {
      return row.object;
    }
  }
  return 0;
}

TEST_F(CaptureAdminTest, TheOpenHandleSnapshotNamesObjectsOpenedBeforeTheStart) {
  const test_support::ScopedTempDir directory;
  const std::filesystem::path path = directory.path() / L"opened-before.txt";
  std::ofstream(path) << "mock";
  {
    const wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(file.is_valid());
    const ScopedTestKey key;
    const std::uint64_t file_object = ObjectOf(file.get());
    const std::uint64_t key_object = ObjectOf(key.get());
    ASSERT_NE(file_object, 0U);
    ASSERT_NE(key_object, 0U);
    std::unique_ptr<CaptureSessions> sessions = Sessions();
    const Result<void> started = sessions->Start(TestOptions(), std::stop_token());
    ASSERT_TRUE(started.has_value()) << started.error().ToString();
    const std::shared_ptr<const OpenObjects> open = sessions->open_objects();
    ASSERT_NE(open, nullptr);
    EXPECT_TRUE(open->incomplete.empty()) << open->incomplete;
    const std::wstring* file_name = FindOpenObject(open->files, file_object);
    ASSERT_NE(file_name, nullptr);
    EXPECT_TRUE(file_name->ends_with(L"opened-before.txt")) << *file_name;
    const std::wstring* key_name = FindOpenObject(open->keys, key_object);
    ASSERT_NE(key_name, nullptr);
    EXPECT_NE(key_name->find(L"QInternalsTest"), std::wstring::npos);
    EXPECT_TRUE(sessions->Stop());
  }
}

TEST_F(CaptureAdminTest, TheDestructorStopsBothSessions) {
  {
    std::unique_ptr<CaptureSessions> sessions = Sessions();
    ASSERT_TRUE(sessions->Start(TestOptions(), std::stop_token()).has_value());
    EXPECT_EQ(OwnSessions().size(), 2U);
  }
  EXPECT_TRUE(NoOwnSessionAfter(kBound));
}

TEST_F(CaptureAdminTest, TheShutdownStopsBothSessionsAndTheirConsumers) {
  std::unique_ptr<CaptureSessions> sessions = Sessions();
  ASSERT_TRUE(sessions->Start(TestOptions(), std::stop_token()).has_value());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_TRUE(NoOwnSessionAfter(kBound));
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

// A backend whose session start holds for kHold after the session started: a quit then finds the
// session lock held.
class HoldingBackend final : public CaptureBackend {
 public:
  explicit HoldingBackend(std::unique_ptr<CaptureBackend> system) : system_(std::move(system)) {}

  bool Elevated() override { return system_->Elevated(); }
  OpenObjects ReadOpenObjects(const std::stop_token& stop) override {
    return system_->ReadOpenObjects(stop);
  }
  Result<std::unique_ptr<etw::TraceSession>> Start(const etw::SessionSpec& spec) override {
    Result<std::unique_ptr<etw::TraceSession>> started = system_->Start(spec);
    std::fputws(std::format(L"started session {}\n", spec.kind).c_str(), stderr);
    std::fflush(stderr);
    std::this_thread::sleep_for(kHold);
    return started;
  }
  Result<void> StopByName(const etw::SessionSpec& spec) override {
    Result<void> stopped = system_->StopByName(spec);
    std::fputws(std::format(L"stop by name {}\n", spec.kind).c_str(), stderr);
    std::fflush(stderr);
    return stopped;
  }
  etw::LayoutLookup Layouts() override { return system_->Layouts(); }

 private:
  std::unique_ptr<CaptureBackend> system_;
};

// Child: a quit while a start holds the session lock past the 500 ms join. Step 4 stops both
// sessions by name, and the process ends with kShutdownIncompleteExitCode.
TEST(CaptureQuitDuringStartChild, DISABLED_StopsByName) {
  test_support::RecordingLogSink log(true);
  const Result<ProcessKey> self = etw::ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  for (const wchar_t* kind : {L"capture", L"kernel"}) {
    std::fputws(std::format(L"child session {}\n", etw::SessionName(kind, *self)).c_str(), stderr);
  }
  std::fflush(stderr);
  workers::Workers workers({.join_bound = kChildJoinBound}, log);
  workers::TerminableWorker& names = workers.Terminable(L"names");
  CaptureSessions sessions(workers, log,
                           std::make_unique<HoldingBackend>(MakeSystemCaptureBackend(
                               MakeSystemOpenObjects(names, native::RunProbes(), log))));
  static_cast<void>(workers.Submit(
      workers::Pool::kIo, L"capture start", [&sessions](const std::stop_token& stop) {
        const Result<void> started = sessions.Start(TestOptions(), stop);
        EXPECT_FALSE(started.has_value());
      }));
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (OwnSessions().empty() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  ASSERT_FALSE(OwnSessions().empty());
  workers.Shutdown(workers::Trigger::kWindowClose);
  ADD_FAILURE() << "the shutdown returned";
}

[[nodiscard]] std::size_t Occurrences(const std::string& output, const std::string& text) {
  std::size_t count = 0;
  for (std::size_t at = output.find(text); at != std::string::npos;
       at = output.find(text, at + text.size())) {
    ++count;
  }
  return count;
}

TEST(CaptureQuitDuringStartTest, AQuitDuringAStartStopsBothSessionsByName) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"CaptureQuitDuringStartChild", L"StopsByName"),
      kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  const std::string& output = child->output;
  EXPECT_EQ(child->exit_code, workers::kShutdownIncompleteExitCode) << output;
  EXPECT_EQ(Occurrences(output, "stop by name capture"), 1U) << output;
  EXPECT_EQ(Occurrences(output, "stop by name kernel"), 1U) << output;
  EXPECT_EQ(Occurrences(output, "WARN capture: a session call has not returned"), 1U) << output;
  const Result<std::vector<std::wstring>> names = native::ListSessionNames();
  ASSERT_TRUE(names.has_value());
  const std::string prefix = "child session ";
  std::size_t checked = 0;
  for (std::size_t at = output.find(prefix); at != std::string::npos;
       at = output.find(prefix, at + prefix.size())) {
    const std::size_t begin = at + prefix.size();
    std::string name = output.substr(begin, output.find('\n', begin) - begin);
    if (name.ends_with('\r')) {
      name.pop_back();
    }
    const std::wstring wide(name.begin(), name.end());  // ASCII.
    if (std::ranges::contains(*names, wide)) {
      const Result<void> stopped = native::StopSessionByName(wide);
      ADD_FAILURE() << "the child's session " << name << " is listed after it ended; stopped "
                    << stopped.has_value();
    }
    ++checked;
  }
  EXPECT_EQ(checked, 2U) << output;
}

}  // namespace
}  // namespace qi::capture
