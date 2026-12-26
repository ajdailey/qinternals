// The control blocks' names at a capture's start: the rundown's session over a fake backend, and
// its names in the rows.

#include "key_rundown.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "capture_open_keys_rig.h"
#include "fake_capture_backend.h"
#include "qi/capture/capture.h"
#include "qi/capture/event_store.h"
#include "qi/capture/key_block_names.h"
#include "qi/capture/open_objects.h"
#include "qi/common/error.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/workers/workers.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

using test::CaptureOpenKeysTest;
using test::EventBuilder;
using test::FakeBackend;
using test::kRead;
using test::kWindowMs;

constexpr std::uint64_t kBlock = 0xFFFF'C000'0000'1000;
constexpr const wchar_t* kBlockName = L"\\REGISTRY\\MACHINE\\BLOCK";
constexpr std::uint8_t kVersion = 2;

struct KernelEvent {
  std::uint8_t opcode = etw::registry_op::kKcbRundownEnd;
  std::int64_t time = kRead - kWindowMs;
  bool cut = false;
  std::uint64_t block = kBlock;
};

void DeliverKernel(native::EtwEventSink& sink, const KernelEvent& one) {
  EventBuilder built;
  built.U64(L"InitialTime", 0)
      .U32(L"Status", 0)
      .U32(L"Index", 0)
      .Pointer(L"KeyHandle", one.block)
      .Utf16(L"KeyName", u"\\REGISTRY\\MACHINE\\BLOCK");
  native::EtwEvent event = built.Classic(etw::kRegistryClass, one.opcode);
  if (one.cut) {
    event.payload = event.payload.first(sizeof(std::uint64_t));
  }
  event.version = kVersion;
  event.timestamp = one.time;
  sink.OnEvent(event);
}

[[nodiscard]] std::function<void(native::EtwEventSink&)> Events(std::vector<KernelEvent> events) {
  return [events = std::move(events)](native::EtwEventSink& sink) {
    for (const KernelEvent& one : events) {
      DeliverKernel(sink, one);
    }
  };
}

class KeyRundownTest : public CaptureOpenKeysTest {
 public:
  [[nodiscard]] KeyBlockNames Read(std::unique_ptr<FakeBackend> backend) {
    detail::KeyRundown rundown(workers_, log_, std::move(backend));
    return rundown.Read({});
  }
};

TEST_F(KeyRundownTest, TheNamesOfTheStopsRundownAreRead) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->keys_source->DeliverAtStop(
      Events({{}, {.opcode = etw::registry_op::kQuery}, {.opcode = etw::registry_op::kKcbCreate}}));
  const KeyBlockNames read = Read(std::move(backend));
  EXPECT_EQ(read.incomplete, L"");
  ASSERT_EQ(read.names.size(), 1U);
  EXPECT_EQ(read.names.front().block, kBlock);
  EXPECT_EQ(read.names.front().time, kRead - kWindowMs);
  EXPECT_EQ(read.names.front().name, kBlockName);
  EXPECT_EQ(calls_->Taken(),
            (std::vector<std::wstring>{L"start keys", L"open keys", L"stop keys", L"close keys"}));
}

TEST_F(KeyRundownTest, ALossOrAFailureGivesNoNameAndAReason) {
  const auto with = [this](const std::function<void(FakeBackend&)>& fault) {
    std::unique_ptr<FakeBackend> backend = Backend();
    backend->keys_source->DeliverAtStop(Events({{}}));
    fault(*backend);
    const KeyBlockNames read = Read(std::move(backend));
    EXPECT_TRUE(read.names.empty());
    return read.incomplete;
  };
  const std::wstring lost = L"events were lost";
  EXPECT_EQ(with([](FakeBackend& backend) { backend.keys_faults.lost_at_stop = 1; }), lost);
  EXPECT_EQ(with([](FakeBackend& backend) {
              backend.keys_source->DeliverAtStop(Events({{}, {.cut = true}}));
            }),
            lost);
  EXPECT_EQ(with([](FakeBackend& backend) {
              backend.keys_source->DeliverAtStop([](native::EtwEventSink& sink) {
                DeliverKernel(sink, {});
                native::EtwEvent marker;
                marker.provider = etw::kLostEventClass;
                sink.OnEvent(marker);
              });
            }),
            lost);
  EXPECT_EQ(with([](FakeBackend& backend) {
              backend.keys_faults.stop = Error::Win32(test::kErrorBadLength, L"ControlTraceW");
            }),
            lost);
  const std::wstring failed =
      with([](FakeBackend& backend) { backend.keys_source->HoldProcess(); });
  EXPECT_NE(failed, L"");
  EXPECT_NE(failed, lost);
}

// A key that only its control block names.
TEST_F(KeyRundownTest, AKeyIsNamedByItsBlockInTheCapturesRows) {
  for (const bool lost : {false, true}) {
    now_->store(kRead);
    std::unique_ptr<FakeBackend> backend = KeyBackend();
    backend->read_keys = [] { return OpenKeys{.time = kRead, .end = kRead, .keys = {}}; };
    backend->keys_source->DeliverAtStop(Events({{}}));
    backend->keys_faults.lost_at_stop = lost ? 1 : 0;
    const std::shared_ptr<test::FakeSource> kernel = backend->kernel_source;
    const std::unique_ptr<Capture> capture = Make(std::move(backend));
    ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
    EXPECT_TRUE(kernel->Deliver(Events({{.opcode = etw::registry_op::kQuery, .time = kRead + 1},
                                        {.opcode = etw::registry_op::kQuery, .time = kRead + 2}})));
    Deliver({{.time = kRead + 1}, {.time = kRead + 2}});
    EXPECT_TRUE(capture->Stop());
    const std::wstring name = lost ? L"" : kBlockName;
    EXPECT_EQ(Paths(*capture, 2), (std::vector<std::wstring>{name, name}));
    EXPECT_EQ(log_.Count(L"WARN registry key rundown"), lost ? 1U : 0U);
  }
  EXPECT_EQ(log_.Count(L"INFO registry keys: 1 names from the start's rundown, 0 keys without a "
                       L"name for their two control blocks, 0 with another whole name than their "
                       L"control block's, 0 processes marked as a Windows container's, 0 names "
                       L"refused or restarts at a bound"),
            1U);
}

// The sessions count a loss with no marker: a control block's create or delete can be among it.
TEST_F(KeyRundownTest, ALossWithoutAMarkerEndsTheNames) {
  const auto lost = std::make_shared<std::atomic<std::uint32_t>>(0);
  std::unique_ptr<FakeBackend> backend = KeyBackend();
  backend->read_keys = [] { return OpenKeys{.time = kRead, .end = kRead, .keys = {}}; };
  backend->keys_source->DeliverAtStop(Events({{}}));
  backend->faults.lost_now = [lost] { return lost->load(); };
  const std::shared_ptr<test::FakeSource> kernel = backend->kernel_source;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  const auto query_twice = [&](std::int64_t time) {
    EXPECT_TRUE(kernel->Deliver(Events({{.opcode = etw::registry_op::kQuery, .time = time},
                                        {.opcode = etw::registry_op::kQuery, .time = time + 1}})));
    Deliver({{.time = time}, {.time = time + 1}});
  };
  constexpr std::int64_t kLater = kRead + (4 * kWindowMs);
  query_twice(kRead + 1);
  now_->store(kRead + (2 * kWindowMs));
  EXPECT_EQ(Paths(*capture, 2), (std::vector<std::wstring>{kBlockName, kBlockName}));
  lost->store(1);
  ASSERT_TRUE(test::Eventually([&] { return capture->view()->losses.events_lost != 0; }));
  LetTheMergeTurn();
  now_->store(kLater + (2 * kWindowMs));
  // Another key's: the first one keeps the name it has.
  Deliver({{.id = test::kCloseKey, .time = kLater + kWindowMs}});
  query_twice(kLater + kWindowMs + 1);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture, 5).back(), L"");
}

// The object's close and its next open can be among it too: what was known of its key's block goes.
TEST_F(KeyRundownTest, AfterALossWithoutAMarkerAnotherBlockTellsTheObjectsKey) {
  constexpr std::uint64_t kNextBlock = kBlock + 1;
  constexpr std::int64_t kAfter = kRead + (4 * kWindowMs);
  const auto lost = std::make_shared<std::atomic<std::uint32_t>>(0);
  std::unique_ptr<FakeBackend> backend = KeyBackend();
  backend->read_keys = [] { return OpenKeys{.time = kRead, .end = kRead, .keys = {}}; };
  backend->keys_source->DeliverAtStop(Events({{}}));
  backend->faults.lost_now = [lost] { return lost->load(); };
  const std::shared_ptr<test::FakeSource> kernel = backend->kernel_source;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  const auto query_twice = [&](std::int64_t time, std::uint64_t block) {
    EXPECT_TRUE(kernel->Deliver(
        Events({{.opcode = etw::registry_op::kQuery, .time = time, .block = block},
                {.opcode = etw::registry_op::kQuery, .time = time + 1, .block = block}})));
    Deliver({{.time = time}, {.time = time + 1}});
  };
  query_twice(kRead + 1, kBlock);
  now_->store(kRead + (2 * kWindowMs));
  EXPECT_EQ(Paths(*capture, 2).size(), 2U);
  lost->store(1);
  ASSERT_TRUE(test::Eventually([&] { return capture->view()->losses.events_lost != 0; }));
  LetTheMergeTurn();
  now_->store(kAfter + kWindowMs);
  EXPECT_TRUE(kernel->Deliver(
      Events({{.opcode = etw::registry_op::kKcbCreate, .time = kAfter, .block = kNextBlock}})));
  query_twice(kAfter + 1, kNextBlock);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture, 4).back(), kBlockName);
  EXPECT_EQ(log_.Count(L"INFO registry keys: 1 names from the start's rundown, 0 keys without"),
            1U);
}

TEST_F(KeyRundownTest, AStopDuringTheRundownEndsItsSessionAndTheStart) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->keys_source->OutliveStop();
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  const auto started = std::make_shared<test::StopResult>();
  StartOnAWorker(*capture, started);
  ASSERT_TRUE(calls_->Came(L"stop keys"));
  static_cast<void>(capture->Stop());
  EXPECT_EQ(started->Wait(), std::optional<bool>(false));
  EXPECT_EQ(test::CountOf(calls_->Taken(), L"stop keys"), 1U);
  EXPECT_EQ(test::ConsumerThreadsAfter(), std::vector<std::wstring>{});
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

TEST_F(KeyRundownTest, AShutdownStopsTheRundownsSession) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->keys_source->OutliveStop();
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  const auto started = std::make_shared<test::StopResult>();
  StartOnAWorker(*capture, started);
  ASSERT_TRUE(calls_->Came(L"start keys"));
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_TRUE(started->Wait().has_value());
  EXPECT_EQ(test::CountOf(calls_->Taken(), L"stop keys"), 1U);
}

}  // namespace
}  // namespace qi::capture
