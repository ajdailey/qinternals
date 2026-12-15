// DotNetService on Workers with a detector over fakes and a ManualDispatcher: a result per process,
// delivered once; a cancel between two processes; and no busy count.

#include "qi/services/dotnet_service.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <semaphore>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/modules.h"
#include "qi/native/processes.h"
#include "qi/services/operation.h"
#include "qi/snapshot/dotnet.h"
#include "qi/snapshot/dotnet_detector.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;

constexpr milliseconds kBound{30000};
constexpr milliseconds kPoll{100};
constexpr std::uint64_t kGeneration = 5;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr ProcessKey kMock{.pid = 100, .create_time = 1};
constexpr ProcessKey kOther{.pid = 200, .create_time = 1};

// Refuses every open, after `gate` lets it through.
class GatedOpener final : public snapshot::ProcessOpener {
 public:
  explicit GatedOpener(std::shared_ptr<std::counting_semaphore<>> gate,
                       std::shared_ptr<std::atomic<int>> opens)
      : gate_(std::move(gate)), opens_(std::move(opens)) {}
  [[nodiscard]] Result<std::unique_ptr<snapshot::OpenedProcess>> Open(
      std::uint32_t /*pid*/, native::ProcessAccess /*access*/) override {
    ++*opens_;
    gate_->acquire();
    return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock open"));
  }

 private:
  std::shared_ptr<std::counting_semaphore<>> gate_;
  std::shared_ptr<std::atomic<int>> opens_;
};

class DotNetServiceTest : public ::testing::Test {
 protected:
  using Received = std::optional<Result<std::shared_ptr<const snapshot::DotNetResults>>>;

  void SetUp() override {
    service_ =
        MakeDotNetService(std::make_unique<snapshot::DotNetDetector>(snapshot::DotNetSources{
                              .opener = std::make_unique<GatedOpener>(gate_, opens_),
                              .loader = std::make_unique<snapshot::RegionOnlyLoaderWalk>(L"mock"),
                              .exports = std::make_unique<snapshot::FileImageExports>()}),
                          workers_, dispatcher_);
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] DotNetService& service() { return *service_; }
  [[nodiscard]] std::counting_semaphore<>& gate() { return *gate_; }
  [[nodiscard]] int opens() const { return opens_->load(); }
  // Drains until `done` holds or kBound passes; whether it held.
  bool DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
    return done();
  }
  // What `received` holds; a success without results for nothing.
  [[nodiscard]] static Result<std::shared_ptr<const snapshot::DotNetResults>> ResultOf(
      const Received& received) {
    return received.value_or(std::shared_ptr<const snapshot::DotNetResults>());
  }
  // A check of kMock and kOther, recorded in `received`.
  [[nodiscard]] Ticket Detect(const std::shared_ptr<Received>& received) {
    return service_->Detect(
        {{.process = kMock, .image_path = {}}, {.process = kOther, .image_path = {}}}, kGeneration,
        [received](std::uint64_t generation,
                   Result<std::shared_ptr<const snapshot::DotNetResults>> result) {
          EXPECT_EQ(generation, kGeneration);
          EXPECT_FALSE(received->has_value()) << "one completion";
          *received = std::move(result);
        });
  }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  test_support::ManualDispatcher dispatcher_;
  std::shared_ptr<std::counting_semaphore<>> gate_ = std::make_shared<std::counting_semaphore<>>(0);
  std::shared_ptr<std::atomic<int>> opens_ = std::make_shared<std::atomic<int>>(0);
  std::unique_ptr<DotNetService> service_;
};

TEST_F(DotNetServiceTest, EachProcessHasItsResult) {
  gate().release(2);
  const auto received = std::make_shared<Received>();
  const Ticket ticket = Detect(received);
  ASSERT_TRUE(DrainUntil([&received] { return received->has_value(); }));
  const auto results = ResultOf(*received).value_or(nullptr);
  ASSERT_NE(results, nullptr);
  ASSERT_EQ(results->size(), 2U);
  for (const ProcessKey& process : {kMock, kOther}) {
    const Result<bool>* result = snapshot::FindDotNet(results.get(), process);
    ASSERT_NE(result, nullptr);
    ASSERT_FALSE(*result);
    EXPECT_EQ(result->error().code(), kErrorAccessDenied);
  }
}

TEST_F(DotNetServiceTest, ACancelStopsBeforeTheNextProcess) {
  const auto received = std::make_shared<Received>();
  Ticket ticket = Detect(received);
  ASSERT_TRUE(DrainUntil([this] { return opens() == 1; })) << "inside the first check";
  ticket.Cancel();
  gate().release(2);
  ASSERT_TRUE(DrainUntil([&received] { return received->has_value(); }));
  const auto canceled = ResultOf(*received);
  ASSERT_FALSE(canceled);
  EXPECT_EQ(canceled.error().code(), kErrorCancelled);
  EXPECT_EQ(opens(), 1);
}

}  // namespace
}  // namespace qi::services
