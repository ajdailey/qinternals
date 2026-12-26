// Handles whose name query blocks: a synchronous pipe read and a synchronous directory change
// wait held by a fixture thread. The query is ended at the worker's deadline with the pending I/O
// reason, the worker is replaced each time without a leak, and a shutdown with a query blocked
// ends it within the join bound.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "names_fixture.h"
#include "qi/names/name_resolver.h"
#include "qi/names/name_sources.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"

namespace qi::names {
namespace {

using std::chrono::milliseconds;
using test::AvailableReport;
using test::NamesOf;
using test::RefOf;
using test::TakeSnapshot;
using test_support::HandleCountGuard;
using test_support::RecordingLogSink;
using test_support::ScopedTempDir;

constexpr std::optional<std::int64_t> kUnchanged = 0;
constexpr std::size_t kTerminations = 300;
constexpr std::size_t kChangeWords = 256;
constexpr milliseconds kPendingBound{5000};
constexpr milliseconds kPoll{10};
// The join bound, which holds the name query's deadline.
constexpr milliseconds kShutdownBound = workers::kDefaultJoinBound;

// An anonymous pipe, synchronous, whose read end a fixture thread reads until Release writes.
struct PipeFixture {
  wil::unique_handle read;
  wil::unique_handle write;

  PipeFixture() {
    if (CreatePipe(read.put(), write.put(), nullptr, 0) == FALSE) {
      ADD_FAILURE() << "CreatePipe failed: " << GetLastError();
    }
  }
  // Blocks the calling thread in ReadFile until Release.
  void Hold() const {
    std::array<char, 1> byte{};
    DWORD read_bytes = 0;
    static_cast<void>(ReadFile(read.get(), byte.data(), 1, &read_bytes, nullptr));
  }
  void Release() const {
    const char byte = 0;
    DWORD written = 0;
    static_cast<void>(WriteFile(write.get(), &byte, 1, &written, nullptr));
  }
};

// Resolves `ref` until the fixture's I/O is pending and the query gives kPendingIo, at most
// kPendingBound: the fixture thread can still be on its way into its blocking call.
[[nodiscard]] bool ResolvesPending(NameResolver& resolver, const HandleRef& ref) {
  const auto deadline = std::chrono::steady_clock::now() + kPendingBound;
  while (std::chrono::steady_clock::now() < deadline) {
    if (resolver.Resolve(ref, std::stop_token()).reason == NameReason::kPendingIo) {
      return true;
    }
  }
  return false;
}

// The number of qi- threads once exactly one is the name worker, or the last count after
// kPendingBound: a replacement names itself only after it starts running, and a terminated worker
// can stay in the system's thread list for a moment.
[[nodiscard]] std::size_t QiThreadCountWithOneNameWorker() {
  const auto deadline = std::chrono::steady_clock::now() + kPendingBound;
  for (;;) {
    const std::vector<std::wstring> names = test_support::QiThreadNames();
    if (std::ranges::count(names, std::wstring(L"qi-names")) == 1 ||
        std::chrono::steady_clock::now() >= deadline) {
      return names.size();
    }
    std::this_thread::sleep_for(kPoll);
  }
}

class BlockingTest : public ::testing::Test {
 protected:
  [[nodiscard]] workers::Workers& workers() { return workers_; }
  [[nodiscard]] workers::TerminableWorker& worker() { return *worker_; }
  [[nodiscard]] RecordingLogSink& log() { return log_; }

 private:
  // Echoes: a shutdown that ends the process tells why in a WARN only.
  RecordingLogSink log_{true};
  workers::Workers workers_{{}, log_};
  workers::TerminableWorker* worker_ = &workers_.Terminable(L"names");
};

TEST_F(BlockingTest, APendingPipeReadGivesThePendingIoReason) {
  const auto pipe = std::make_shared<PipeFixture>();
  static_cast<void>(
      workers().Dedicated(L"fixture", [pipe](const std::stop_token& /*stop*/) { pipe->Hold(); }));
  const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
  const std::optional<HandleRef> ref = RefOf(*taken, pipe->read.get());
  ASSERT_TRUE(ref);
  NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                        test::LocalAccounts());
  EXPECT_TRUE(ResolvesPending(resolver, *ref));
  EXPECT_GE(worker().abandoned(), 1U);
  pipe->Release();
  workers().Shutdown(workers::Trigger::kRunEnd);
}

// Another handle to an object whose query was given up costs no second deadline.
TEST_F(BlockingTest, AnotherHandleToAPendingObjectIsNotQueried) {
  const auto pipe = std::make_shared<PipeFixture>();
  wil::unique_handle second;
  ASSERT_NE(DuplicateHandle(GetCurrentProcess(), pipe->read.get(), GetCurrentProcess(),
                            second.put(), 0, FALSE, DUPLICATE_SAME_ACCESS),
            FALSE);
  static_cast<void>(
      workers().Dedicated(L"fixture", [pipe](const std::stop_token& /*stop*/) { pipe->Hold(); }));
  const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
  const std::optional<HandleRef> first = RefOf(*taken, pipe->read.get());
  const std::optional<HandleRef> other = RefOf(*taken, second.get());
  ASSERT_TRUE(first && other);
  EXPECT_EQ(first.value_or(HandleRef{}).object, other.value_or(HandleRef{}).object);
  NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                        test::LocalAccounts());
  EXPECT_TRUE(ResolvesPending(resolver, *first));
  const std::uint64_t abandoned = worker().abandoned();
  EXPECT_EQ(resolver.Resolve(*other, std::stop_token()).reason, NameReason::kPendingIo);
  EXPECT_EQ(worker().abandoned(), abandoned);
  pipe->Release();
  workers().Shutdown(workers::Trigger::kRunEnd);
}

TEST_F(BlockingTest, APendingDirectoryWaitGivesThePendingIoReason) {
  const ScopedTempDir directory;
  auto watched = std::make_shared<wil::unique_hfile>(
      CreateFileW(directory.path().c_str(), FILE_LIST_DIRECTORY,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                  FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  ASSERT_TRUE(*watched);
  static_cast<void>(workers().Dedicated(L"fixture", [watched](const std::stop_token& /*stop*/) {
    // DWORD-aligned, as the call requires.
    std::array<DWORD, kChangeWords> changes{};
    DWORD returned = 0;
    static_cast<void>(
        ReadDirectoryChangesW(watched->get(), changes.data(), static_cast<DWORD>(sizeof(changes)),
                              FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, &returned, nullptr, nullptr));
  }));
  const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
  const std::optional<HandleRef> ref = RefOf(*taken, watched->get());
  ASSERT_TRUE(ref);
  NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                        test::LocalAccounts());
  EXPECT_TRUE(ResolvesPending(resolver, *ref));
  // A new file ends the wait.
  const wil::unique_hfile created(CreateFileW((directory.path() / L"mock.txt").c_str(),
                                              GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                              FILE_ATTRIBUTE_NORMAL, nullptr));
  EXPECT_TRUE(created);
  workers().Shutdown(workers::Trigger::kRunEnd);
}

// P3: no thread or handle left behind by 300 terminations and replacements.
TEST_F(BlockingTest, ThreeHundredTerminationsLeaveNoThreadOrHandle) {
  const auto pipe = std::make_shared<PipeFixture>();
  static_cast<void>(
      workers().Dedicated(L"fixture", [pipe](const std::stop_token& /*stop*/) { pipe->Hold(); }));
  const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
  const std::optional<HandleRef> found = RefOf(*taken, pipe->read.get());
  ASSERT_TRUE(found);
  HandleRef ref = *found;
  ref.object = 0;  // Each resolve queries: the resolver remembers no object.
  NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                        test::LocalAccounts());
  ASSERT_TRUE(ResolvesPending(resolver, ref));
  const std::size_t threads = QiThreadCountWithOneNameWorker();
  const std::uint64_t started = worker().threads_started();
  const HandleCountGuard guard;
  std::size_t pending = 0;
  for (std::size_t i = 0; i < kTerminations; ++i) {
    pending += resolver.Resolve(ref, std::stop_token()).reason == NameReason::kPendingIo ? 1 : 0;
  }
  EXPECT_EQ(pending, kTerminations);
  EXPECT_EQ(worker().threads_started(), started + kTerminations);
  EXPECT_EQ(guard.Delta(), kUnchanged);
  EXPECT_EQ(QiThreadCountWithOneNameWorker(), threads);
  pipe->Release();
  workers().Shutdown(workers::Trigger::kRunEnd);
}

// parity.md "Blocked name query": a shutdown with a query blocked completes within the join bound
// plus the deadline, logs the abandoned worker, and starts no replacement. The fixture thread is
// abandonable, so the join does not wait on its read.
TEST_F(BlockingTest, AShutdownWithABlockedQueryEndsItInTime) {
  const auto pipe = std::make_shared<PipeFixture>();
  static_cast<void>(workers().DedicatedAbandonable(
      L"fixture", [pipe](const std::stop_token& /*stop*/) { pipe->Hold(); }));
  const std::shared_ptr<const snapshot::HandleSnapshot> taken = TakeSnapshot();
  const std::optional<HandleRef> found = RefOf(*taken, pipe->read.get());
  ASSERT_TRUE(found);
  HandleRef ref = *found;
  ref.object = 0;  // Each resolve queries: the resolver remembers no object.
  NameResolver resolver(ChooseNameSources(AvailableReport(), worker()), NamesOf(taken),
                        test::LocalAccounts());
  ASSERT_TRUE(ResolvesPending(resolver, ref));

  std::atomic<bool> entering{false};
  std::atomic<NameReason> reason{NameReason::kNone};
  static_cast<void>(
      workers().Submit(workers::Pool::kIo, L"names", [&](const std::stop_token& /*stop*/) {
        entering = true;
        // The task's own token stops at step 2; the query ignores it once queued.
        reason = resolver.Resolve(ref, std::stop_token()).reason;
      }));
  // Shutdown only once the call is inside the query: a shutdown before the worker takes the call
  // stops it unrun.
  const auto entered_by = std::chrono::steady_clock::now() + kPendingBound;
  while (!(entering && worker().in_call()) && std::chrono::steady_clock::now() < entered_by) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(entering && worker().in_call());
  const auto started = std::chrono::steady_clock::now();
  workers().Shutdown(workers::Trigger::kRunEnd);
  EXPECT_LT(std::chrono::steady_clock::now() - started, kShutdownBound);
  EXPECT_EQ(reason.load(), NameReason::kPendingIo);
  EXPECT_EQ(log().Count(L"call abandoned after 250 ms"), worker().abandoned());
  EXPECT_EQ(log().Count(L"no replacement, shutting down"), 1U);
  pipe->Release();
  EXPECT_TRUE(test_support::QiThreadsAfter(kPendingBound).empty());
}

}  // namespace
}  // namespace qi::names
