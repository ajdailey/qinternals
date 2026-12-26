// Admin lane: needs an elevated token. The whole capture on this system: this process's file,
// registry, process and network actions are rows with path, result, process and stack; a file and a
// key opened before the start have their paths; a command line past the kernel record's cut is
// whole; the costly option starts or reports unavailable; and no session or qi- thread is left
// after a stop, the destructor and the shutdown.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "own_sessions.h"
#include "qi/capture/capture.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/open_objects.h"
#include "qi/common/expected.h"
#include "qi/native/performance_clock.h"
#include "qi/native/probes.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/terminable.h"
#include "qi/workers/workers.h"
#include "scoped_test_key.h"

namespace qi::capture {
namespace {

using test::NoOwnSessionAfter;
using test::OwnSessions;

constexpr std::chrono::milliseconds kBound{30000};
constexpr std::chrono::milliseconds kPoll{100};

using Matches = std::function<bool(const EventRow&)>;

class CaptureRowsAdminTest : public ::testing::Test {
 public:
  void TearDown() override {
    capture_.reset();
    workers_.Shutdown(workers::Trigger::kRunEnd);
    EXPECT_TRUE(NoOwnSessionAfter(kBound));
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  }

  void Start(const CaptureOptions& options = {}) {
    const Result<void> started =
        capture_->Start(options, StoreLimits{.bytes = std::size_t{128} << 20}, std::stop_token());
    ASSERT_TRUE(started.has_value()) << started.error().ToString();
    EXPECT_EQ(OwnSessions().size(), 2U);
  }

  // The first row `matches` accepts, polled for until kBound. `found_` keeps it readable.
  [[nodiscard]] std::optional<EventRow> WaitFor(const Matches& matches) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    for (;;) {
      const auto view = std::make_shared<const StoreView>(capture_->view()->store->View());
      for (std::uint64_t i = view->first(); i < view->end(); ++i) {
        std::optional<EventRow> row = view->At(i);
        if (row && matches(*row)) {
          found_.push_back(view);
          return row;
        }
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        return std::nullopt;
      }
      std::this_thread::sleep_for(kPoll);
    }
  }

  // Prints what the capture measured, so a passing run's log has it.
  void PrintView(std::string_view label) const {
    const std::shared_ptr<const CaptureView> view = capture_->view();
    static_cast<void>(std::fputs(
        std::format(
            "{}: events {}, dropped {}, late {}, early {}, unpaired {}, lone completions {}, "
            "lone paths {}, half stacks {}, lone user stacks {}, peak held {}, lag {} ms, retained "
            "{} bytes and {} outside the store\n",
            label, view->events, view->dropped, view->merge.late, view->merge.early,
            view->merge.unpaired, view->merge.lone_ends, view->merge.lone_paths,
            view->merge.half_stacks, view->merge.lone_stacks, view->merge.peak_held,
            view->lag.count(), view->retained.Total(), view->merge_bytes.Total())
            .c_str(),
        stderr));
  }

  // Echoes: a shutdown that ends the process tells why in a WARN only.
  test_support::RecordingLogSink log_{true};
  workers::Workers workers_{{}, log_};
  workers::TerminableWorker& names_ = workers_.Terminable(L"names");
  workers::TerminableWorker& reads_ = workers_.Terminable(L"capture-reads");
  std::unique_ptr<Capture> capture_ = std::make_unique<Capture>(
      workers_, log_,
      MakeSystemCaptureBackend(MakeSystemOpenObjects(names_, native::RunProbes(), log_)),
      SystemCaptureEnvironment(std::make_shared<workers::BoundedProcessReads>(reads_)));
  std::vector<std::shared_ptr<const StoreView>> found_;
  std::uint32_t self_ = GetCurrentProcessId();
};

[[nodiscard]] bool Succeeded(const EventRow& row) {
  return (row.event().flags & event_flag::kHasStatus) != 0 && row.event().status == 0;
}

// Whether a frame of the row lies in the module whose path ends in `file`, or in any known one.
[[nodiscard]] bool HasFrameIn(const EventRow& row, std::wstring_view file = {}) {
  return std::ranges::any_of(row.Frames(), [&](const FrameRow& frame) {
    const std::optional<ModuleRow> module = row.Module(frame.module);
    return module && row.Text(module->path).ends_with(file);
  });
}

// The row's frames, one a line, with their modules: tells a row without user frames from one whose
// module is missing.
[[nodiscard]] std::wstring FrameText(const EventRow& row) {
  std::wstring text = std::format(L"{} frames\n", row.Frames().size());
  for (const FrameRow& frame : row.Frames()) {
    const std::optional<ModuleRow> module = row.Module(frame.module);
    text += std::format(L"  0x{:016X} {}\n", frame.address,
                        module ? row.Text(module->path) : std::wstring_view(L"(no module)"));
  }
  return text;
}

TEST_F(CaptureRowsAdminTest, EachActionIsARowWithItsPathResultProcessAndStack) {
  const test_support::ScopedTempDir directory;
  const std::filesystem::path before = directory.path() / L"opened-before.txt";
  const wil::unique_hfile file(CreateFileW(before.c_str(), GENERIC_READ | GENERIC_WRITE,
                                           FILE_SHARE_READ, nullptr, CREATE_NEW,
                                           FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(file.is_valid());
  const test::ScopedTestKey key;
  Start();
  if (HasFatalFailure()) {
    return;
  }

  DWORD written = 0;
  const std::int64_t before_write = native::PerformanceCounterNow();
  EXPECT_TRUE(WriteFile(file.get(), "mock", 4, &written, nullptr));
  const std::int64_t after_write = native::PerformanceCounterNow();
  EXPECT_EQ(written, 4U);
  key.SetValue(1);
  {
    const wil::unique_hfile created(CreateFileW((directory.path() / L"created.txt").c_str(),
                                                GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                                FILE_ATTRIBUTE_NORMAL, nullptr));
    EXPECT_TRUE(created.is_valid());
  }
  const std::wstring tail(3000, L'x');
  test_support::SuspendedChild child(L"cmd.exe /d /k rem " + tail);
  ASSERT_TRUE(child.started());
  Result<native::testing::LoopbackSocket> receiver =
      native::testing::LoopbackSocket::BindUdp(false);
  Result<native::testing::LoopbackSocket> sender = native::testing::LoopbackSocket::BindUdp(false);
  ASSERT_TRUE(receiver.has_value() && sender.has_value());
  const std::vector<std::byte> datagram(123, std::byte{1});
  EXPECT_TRUE(sender->SendTo(*receiver, datagram).has_value());

  const auto mine = [this](const EventRow& row, EventKind kind) {
    return row.event().kind == kind && row.Process().pid == self_;
  };
  const std::optional<EventRow> write = WaitFor([&](const EventRow& row) {
    return mine(row, EventKind::kFileWrite) && row.Path().ends_with(L"opened-before.txt");
  });
  if (!write) {
    GTEST_FAIL() << "the write to the file opened before the start";
  }
  EXPECT_TRUE(Succeeded(*write));
  EXPECT_EQ(write->event().size, 4U);
  EXPECT_GE(write->event().duration, 0);
  EXPECT_GE(write->event().time, before_write) << "the rows and the merge share one clock";
  EXPECT_LE(write->event().time + write->event().duration, after_write);
  // Loaded long before the start: its rundown names it.
  EXPECT_TRUE(HasFrameIn(*write, L"\\ntdll.dll")) << FrameText(*write);
  // Windows gives the two parts of a write's stack in two events.
  constexpr std::uint64_t kKernelHalf = std::uint64_t{1} << 63U;
  const std::vector<FrameRow> frames = write->Frames();
  const auto in_kernel = [](const FrameRow& frame) { return frame.address >= kKernelHalf; };
  EXPECT_TRUE(std::ranges::any_of(frames, in_kernel)) << FrameText(*write);
  EXPECT_FALSE(std::ranges::all_of(frames, in_kernel)) << FrameText(*write);
  EXPECT_EQ(write->event().flags & event_flag::kHalfStack, 0);
  EXPECT_NE(write->Process().create_time, 0U);

  const std::optional<EventRow> value = WaitFor([&](const EventRow& row) {
    return mine(row, EventKind::kRegSetValue) && row.Path().ends_with(L"\\MockValue");
  });
  if (!value) {
    GTEST_FAIL() << "the value set in the key opened before the start";
  }
  EXPECT_NE(value->Path().find(L"QInternalsTest"), std::wstring_view::npos)
      << std::wstring(value->Path());
  EXPECT_TRUE(Succeeded(*value));
  EXPECT_FALSE(value->Frames().empty());

  const std::optional<EventRow> create = WaitFor([&](const EventRow& row) {
    return mine(row, EventKind::kFileCreate) && row.Path().ends_with(L"\\created.txt");
  });
  if (!create) {
    GTEST_FAIL() << "no row of the file created";
  }
  EXPECT_TRUE(Succeeded(*create));

  const std::optional<EventRow> start = WaitFor([&](const EventRow& row) {
    return row.event().kind == EventKind::kProcessStart && row.Process().pid == child.id();
  });
  if (!start) {
    GTEST_FAIL() << "no row of the process started";
  }
  EXPECT_EQ(start->Process().parent_pid, self_);
  EXPECT_TRUE(start->Text(start->Process().image).ends_with(L"cmd.exe"));
  EXPECT_TRUE(start->Detail().ends_with(tail)) << start->Detail().size() << " characters";

  EXPECT_TRUE(WaitFor([&](const EventRow& row) {
                return mine(row, EventKind::kUdpSend) && row.event().size == datagram.size();
              }).has_value());
  // A process that starts now has its modules from its loads.
  EXPECT_TRUE(child.Resume());
  EXPECT_TRUE(WaitFor([&](const EventRow& row) {
                return row.Process().pid == child.id() && row.event().frames != 0 &&
                       HasFrameIn(row);
              }).has_value());
  PrintView("rows");
  EXPECT_TRUE(capture_->Stop()) << capture_->view()->reason;
  EXPECT_EQ(capture_->view()->merge.held, 0U);
  EXPECT_TRUE(NoOwnSessionAfter(kBound));
}

TEST_F(CaptureRowsAdminTest, TheCostlyOptionStartsOrReportsUnavailable) {
  CaptureOptions options;
  options.filter_operations = true;
  Start(options);
  if (HasFatalFailure()) {
    return;
  }
  const FilterRows filter = capture_->view()->filter;
  if (filter.on) {
    const test_support::ScopedTempDir directory;
    ULARGE_INTEGER available{};
    EXPECT_TRUE(GetDiskFreeSpaceExW(directory.path().c_str(), &available, nullptr, nullptr));
    EXPECT_TRUE(WaitFor([this](const EventRow& row) {
                  return row.event().kind == EventKind::kVolumeQuery && row.Process().pid == self_;
                }).has_value());
  } else {
    EXPECT_TRUE(filter.unavailable.starts_with(L"unavailable on this Windows build"));
    static_cast<void>(std::fputws((filter.unavailable + L"\n").c_str(), stderr));
  }
  PrintView("costly option");
  static_cast<void>(capture_->Stop());
  EXPECT_TRUE(NoOwnSessionAfter(kBound));
}

TEST_F(CaptureRowsAdminTest, TheDestructorEndsTheCapture) {
  Start();
  capture_.reset();
  EXPECT_TRUE(NoOwnSessionAfter(kBound));
}

TEST_F(CaptureRowsAdminTest, TheShutdownEndsTheCapture) {
  Start();
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_TRUE(NoOwnSessionAfter(kBound));
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  EXPECT_EQ(capture_->phase(), CapturePhase::kStopped);
}

}  // namespace
}  // namespace qi::capture
