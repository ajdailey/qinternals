// Win32Dispatcher on the test thread: tasks from a worker run in order on the UI thread, a burst
// yields after the drain budget, a stall over 100 ms is logged (planted for the stall check) with
// its spans, a window's first show does not count but the messages QInternals handles inside it do,
// also inside a show nested in another, Close drops queued and later tasks, Defer and After run
// from their own messages, PumpEach sees a value Pump misses, one that cannot be scheduled is
// logged once and closes nothing, and a window message that throws is logged.

#include "qi/ui/win32_dispatcher.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "gui_fixture.h"
#include "qi/common/log_sink.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/ui/window.h"
#include "qi/workers/workers.h"

namespace qi::ui::test {
namespace {

using std::chrono::milliseconds;

constexpr std::size_t kPosts = 100;
constexpr int kBurst = 10;
constexpr milliseconds kBurstTask{10};
constexpr milliseconds kStall{150};
constexpr milliseconds kOuterSpan{80};
constexpr milliseconds kInnerSpan{30};
constexpr milliseconds kBriefSpan{2};
constexpr milliseconds kOutsideSpans{25};
constexpr milliseconds kShortTimer{10};
constexpr milliseconds kLaterTimer{20};
constexpr milliseconds kAfterTimers{50};
constexpr int kCanceledMark = 9;
constexpr int kTimerMark = 4;
constexpr std::size_t kClassLength = 64;
constexpr int kSide = 40;
constexpr const wchar_t* kHookedClass = L"QInternalsHookedShowTest";
constexpr const wchar_t* kNestingClass = L"QInternalsNestingShowTest";

// Spins kStall before the window procedure of a kHookedClass window gets WM_SHOWWINDOW (shown):
// slow work inside a first show outside QInternals' handlers, as the DWM redirection bitmap's GPU
// allocation is. No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser
// stops at CALLBACK here.
LRESULT SlowHookedShow(int code, WPARAM wparam, LPARAM lparam) {
  const auto* sent = std::bit_cast<const CWPSTRUCT*>(lparam);
  std::array<wchar_t, kClassLength> name{};
  if (code == HC_ACTION && sent != nullptr && sent->message == WM_SHOWWINDOW &&
      sent->wParam != FALSE &&
      GetClassNameW(sent->hwnd, name.data(), static_cast<int>(name.size())) > 0 &&
      std::wstring_view(name.data()) == kHookedClass) {
    Spin(kStall);
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

// The total of `stall`'s listed left-out spans; two that overlap fail the test.
[[nodiscard]] Stall::Clock::duration Listed(const Stall& stall) {
  std::vector<Stall::Span> spans = stall.shows;
  std::ranges::sort(spans);
  Stall::Clock::duration total{};
  for (std::size_t i = 0; i < spans.size(); ++i) {
    if (i > 0) {
      EXPECT_GE(spans.at(i).first, spans.at(i - 1).second) << "left-out spans overlap";
    }
    total += spans.at(i).second - spans.at(i).first;
  }
  return total;
}

// True when a listed left-out span of `stall` overlaps `inner`'s run.
[[nodiscard]] bool ListsAnyOf(const Stall& stall, const Stall& inner) {
  return std::ranges::any_of(stall.shows, [&inner](const Stall::Span& span) {
    return span.first < inner.end && inner.start < span.second;
  });
}

// A window whose WM_APP handler throws.
class ThrowingWindow final : public Window {
 public:
  explicit ThrowingWindow(Win32Dispatcher& dispatcher) : Window(dispatcher) {}
  [[nodiscard]] bool Open() {
    return Create(L"QInternalsThrowingTest", 0, WS_POPUP, L"", nullptr, RECT{});
  }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override {
    if (message == WM_APP) {
      throw std::runtime_error("mock failure");
    }
    return DefWindowProcW(hwnd(), message, wparam, lparam);
  }
};

// A top-level window of class `class_name`. Its WM_SHOWWINDOW handler (shown) spins kStall when
// `slow`, and first-shows `inner` when one is given.
class ShowTestWindow final : public Window {
 public:
  ShowTestWindow(Win32Dispatcher& dispatcher, const wchar_t* class_name, bool slow,
                 ShowTestWindow* inner = nullptr)
      : Window(dispatcher), class_name_(class_name), slow_(slow), inner_(inner) {}
  [[nodiscard]] bool Open() {
    return Create(class_name_, WS_EX_TOOLWINDOW, WS_POPUP, L"", nullptr,
                  RECT{.left = 0, .top = 0, .right = kSide, .bottom = kSide});
  }
  void Show() { ShowTopLevel(SW_SHOWNOACTIVATE); }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override {
    if (message == WM_SHOWWINDOW && wparam != FALSE) {
      if (slow_) {
        Spin(kStall);
      }
      if (inner_ != nullptr) {
        inner_->Show();
      }
    }
    return DefWindowProcW(hwnd(), message, wparam, lparam);
  }

  const wchar_t* class_name_;
  bool slow_;
  ShowTestWindow* inner_;
};

// The window ShowFromHook first-shows; null for none.
[[nodiscard]] ShowTestWindow*& HookedInner() {
  static ShowTestWindow* inner = nullptr;
  return inner;
}

// First-shows HookedInner() before the window procedure of a kNestingClass window gets
// WM_SHOWWINDOW (shown): a show directly inside another, with no QInternals handler between.
LRESULT ShowFromHook(int code, WPARAM wparam, LPARAM lparam) {
  const auto* sent = std::bit_cast<const CWPSTRUCT*>(lparam);
  std::array<wchar_t, kClassLength> name{};
  ShowTestWindow* inner = HookedInner();
  if (code == HC_ACTION && sent != nullptr && inner != nullptr && sent->message == WM_SHOWWINDOW &&
      sent->wParam != FALSE &&
      GetClassNameW(sent->hwnd, name.data(), static_cast<int>(name.size())) > 0 &&
      std::wstring_view(name.data()) == kNestingClass) {
    HookedInner() = nullptr;
    inner->Show();
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

class Win32DispatcherTest : public ::testing::Test {
 protected:
  test_support::RecordingLogSink log_;
  Win32Dispatcher dispatcher_{log_};
};

TEST_F(Win32DispatcherTest, WorkerPostsRunInOrderOnTheUiThread) {
  workers::Workers workers({}, log_);
  std::vector<std::size_t> order;
  std::vector<std::thread::id> threads;
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"poster",
                                   [this, &order, &threads](const std::stop_token& /*stop*/) {
                                     for (std::size_t i = 0; i < kPosts; ++i) {
                                       dispatcher_.Post(L"mock task", [i, &order, &threads] {
                                         order.push_back(i);
                                         threads.push_back(std::this_thread::get_id());
                                       });
                                     }
                                   }));
  ASSERT_TRUE(Pump([&order] { return order.size() == kPosts; }));
  for (std::size_t i = 0; i < kPosts; ++i) {
    EXPECT_EQ(order.at(i), i);
  }
  EXPECT_TRUE(std::ranges::all_of(
      threads, [](std::thread::id id) { return id == std::this_thread::get_id(); }));
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST_F(Win32DispatcherTest, ABurstYieldsAfterTheDrainBudget) {
  int ran = 0;
  for (int i = 0; i < kBurst; ++i) {
    dispatcher_.Post(L"mock task", [&ran] {
      Spin(kBurstTask);
      ++ran;
    });
  }
  // One wake: about kDrainBudget of tasks, then another wake for the rest.
  MSG message{};
  ASSERT_NE(PeekMessageW(&message, dispatcher_.window(), WM_APP + 1, WM_APP + 1, PM_REMOVE), 0);
  static_cast<void>(DispatchMessageW(&message));
  EXPECT_GE(ran, 3);
  EXPECT_LT(ran, kBurst);
  ASSERT_TRUE(Pump([&ran] { return ran == kBurst; }));
  EXPECT_EQ(dispatcher_.stalls(), 0U);
}

// Planted for the stall check: a task of 150 ms posted through the Dispatcher interface, then a
// deferred one. Each stall carries its task's name.
TEST_F(Win32DispatcherTest, ATaskOver100MsIsALoggedStall) {
  bool ran = false;
  workers::Dispatcher& posting = dispatcher_;
  posting.Post(L"mock worker result", [&ran] {
    Spin(kStall);
    ran = true;
  });
  ASSERT_TRUE(Pump([&ran] { return ran; }));
  EXPECT_EQ(dispatcher_.stalls(), 1U);
  EXPECT_GE(dispatcher_.longest(), kStall);
  EXPECT_EQ(log_.Count(L"WARN UI task mock worker result took "), 1U);
  bool deferred = false;
  dispatcher_.Defer(L"mock deferred", [&deferred] {
    Spin(kStall);
    deferred = true;
  });
  ASSERT_TRUE(Pump([&deferred] { return deferred; }));
  ASSERT_EQ(dispatcher_.stalled().size(), 2U);
  EXPECT_EQ(dispatcher_.stalled().at(0).name, L"mock worker result");
  EXPECT_EQ(dispatcher_.stalled().at(1).name, L"mock deferred");
  EXPECT_EQ(log_.Count(L"WARN UI task mock deferred took "), 1U);
}

// A stall lists the spans in it over 5 ms, longest first, each less the spans inside it, and the
// time outside every span as `other`, in its record and its WARN line. Preemption can lengthen any
// span, so the order is checked as sorted and the brief span's bound is its measured time.
TEST_F(Win32DispatcherTest, AStallListsItsSpansLongestFirst) {
  bool ran = false;
  Stall::Clock::duration brief_took{};
  dispatcher_.Post(L"mock spanned", [this, &ran, &brief_took] {
    {
      const UiSpan outer(dispatcher_, L"mock outer span");
      Spin(kOuterSpan);
      const UiSpan inner(dispatcher_, L"mock inner span");
      Spin(kInnerSpan);
    }
    const Stall::Clock::time_point brief_start = Stall::Clock::now();
    {
      const UiSpan brief(dispatcher_, L"mock brief span");
      Spin(kBriefSpan);
    }
    brief_took = Stall::Clock::now() - brief_start;
    Spin(kOutsideSpans);
    ran = true;
  });
  ASSERT_TRUE(Pump([&ran] { return ran; }));
  ASSERT_EQ(dispatcher_.stalled().size(), 1U);
  const Stall& stall = dispatcher_.stalled().at(0);
  EXPECT_TRUE(stall.spanned);
  const auto named = [&stall](std::wstring_view name) {
    return std::ranges::find(stall.spans, name, &StallSpan::name);
  };
  // The brief span is listed only when it ran over 5 ms.
  const bool brief_listed = named(L"mock brief span") != stall.spans.end();
  EXPECT_TRUE(!brief_listed || brief_took > kSpanListed);
  ASSERT_EQ(stall.spans.size(), brief_listed ? 3U : 2U);
  EXPECT_TRUE(std::ranges::is_sorted(stall.spans, std::ranges::greater{}, &StallSpan::time));
  ASSERT_NE(named(L"mock outer span"), stall.spans.end());
  ASSERT_NE(named(L"mock inner span"), stall.spans.end());
  EXPECT_GE(named(L"mock outer span")->time, kOuterSpan);
  EXPECT_GE(named(L"mock inner span")->time, kInnerSpan);
  EXPECT_GE(stall.other, kOutsideSpans);
  // Each time is whole milliseconds, rounded down; an unlisted brief span stays out of the sum.
  milliseconds listed = stall.other;
  for (const StallSpan& span : stall.spans) {
    listed += span.time;
  }
  EXPECT_LE(listed, stall.counted());
  EXPECT_GE(listed + (brief_listed ? Stall::Clock::duration{} : brief_took) + milliseconds(3),
            stall.counted());
  const std::vector<std::wstring> lines = log_.Lines();
  const auto line = std::ranges::find_if(lines, [](const std::wstring& text) {
    return text.starts_with(L"WARN UI task mock spanned took ");
  });
  ASSERT_NE(line, lines.end());
  // The line lists the record's spans in its order, then `other`.
  std::size_t at = line->find(L"; spans: ");
  ASSERT_NE(at, std::wstring::npos) << *line;
  for (const StallSpan& span : stall.spans) {
    const std::size_t next = line->find(span.name + L" ", at);
    ASSERT_NE(next, std::wstring::npos) << *line;
    at = next;
  }
  EXPECT_NE(line->find(L", other ", at), std::wstring::npos) << *line;
  EXPECT_EQ(line->find(L"mock brief span") != std::wstring::npos, brief_listed) << *line;
}

// A span directly inside a first show records nothing, so the show's time is not counted as a
// span; a span after the show is listed.
TEST_F(Win32DispatcherTest, ASpanInAFirstShowIsNotRecorded) {
  bool ran = false;
  dispatcher_.Post(L"mock span in a show", [this, &ran] {
    const std::size_t show = dispatcher_.ShowStarted();
    {
      const UiSpan in_show(dispatcher_, L"mock span inside the show");
      Spin(kStall);
    }
    dispatcher_.ShowEnded(show);
    {
      const UiSpan after(dispatcher_, L"mock span after the show");
      Spin(kStall);
    }
    ran = true;
  });
  ASSERT_TRUE(Pump([&ran] { return ran; }));
  ASSERT_EQ(dispatcher_.stalled().size(), 1U);
  const Stall& stall = dispatcher_.stalled().at(0);
  ASSERT_EQ(stall.spans.size(), 1U) << stall.SpansText();
  EXPECT_EQ(stall.spans.at(0).name, L"mock span after the show");
  EXPECT_GE(stall.spans.at(0).time, kStall);
  EXPECT_EQ(log_.Count(L"mock span inside the show"), 0U);
}

// A span outside every UI task is ignored; a stall without spans lists none.
TEST_F(Win32DispatcherTest, ASpanOutsideATaskIsIgnored) {
  {
    const UiSpan outside(dispatcher_, L"mock outside span");
    Spin(kBriefSpan);
  }
  bool ran = false;
  dispatcher_.Post(L"mock unspanned", [&ran] {
    Spin(kStall);
    ran = true;
  });
  ASSERT_TRUE(Pump([&ran] { return ran; }));
  ASSERT_EQ(dispatcher_.stalled().size(), 1U);
  EXPECT_FALSE(dispatcher_.stalled().at(0).spanned);
  EXPECT_TRUE(dispatcher_.stalled().at(0).spans.empty());
  EXPECT_EQ(dispatcher_.stalled().at(0).SpansText(), L"");
  EXPECT_EQ(log_.Count(L"spans:"), 0U);
  EXPECT_EQ(log_.Count(L"mock outside span"), 0U);
}

// A window's first ShowWindow, slow outside QInternals' handlers, is left out of the task's
// counted time: no stall and no WARN, a DEBUG line with both times. Its second show and other work
// in the task count, and the stall lists the show's left-out spans.
TEST_F(Win32DispatcherTest, ASlowFirstShowIsNoStall) {
  const wil::unique_hhook hook(
      SetWindowsHookExW(WH_CALLWNDPROC, &SlowHookedShow, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(hook);
  ShowTestWindow first(dispatcher_, kHookedClass, false);
  ShowTestWindow other(dispatcher_, kHookedClass, false);
  ASSERT_TRUE(first.Open());
  ASSERT_TRUE(other.Open());
  int ran = 0;
  dispatcher_.Post(L"mock first show", [&first, &ran] {
    first.Show();
    ++ran;
  });
  ASSERT_TRUE(Pump([&ran] { return ran == 1; }));
  EXPECT_EQ(dispatcher_.stalls(), 0U);
  EXPECT_LE(dispatcher_.longest(), kStallThreshold);
  EXPECT_EQ(log_.Count(L"WARN "), 0U);
  EXPECT_EQ(log_.Count(L"DEBUG UI task mock first show took "), 1U);
  EXPECT_EQ(log_.Count(L"ms counted (first ShowWindow left out)"), 1U);

  dispatcher_.Post(L"mock second show", [&first, &ran] {
    static_cast<void>(ShowWindow(first.hwnd(), SW_HIDE));
    first.Show();
    ++ran;
  });
  dispatcher_.Post(L"mock show and work", [&other, &ran] {
    other.Show();
    Spin(kStall);
    ++ran;
  });
  ASSERT_TRUE(Pump([&ran] { return ran == 3; }));
  ASSERT_EQ(dispatcher_.stalled().size(), 2U);
  EXPECT_EQ(dispatcher_.stalled().at(0).name, L"mock second show");
  EXPECT_TRUE(dispatcher_.stalled().at(0).shows.empty());
  EXPECT_EQ(dispatcher_.stalled().at(1).name, L"mock show and work");
  EXPECT_FALSE(dispatcher_.stalled().at(1).shows.empty());
  EXPECT_EQ(Listed(dispatcher_.stalled().at(1)), dispatcher_.stalled().at(1).left_out);
  EXPECT_GE(dispatcher_.stalled().at(1).counted(), kStall);
}

// A QInternals handler of 150 ms inside a first show is its own stall ("first show message"), and
// its time counts in the task that showed the window.
TEST_F(Win32DispatcherTest, ASlowHandlerInAFirstShowIsAStall) {
  ShowTestWindow window(dispatcher_, L"QInternalsSlowShowTest", true);
  ASSERT_TRUE(window.Open());
  bool ran = false;
  dispatcher_.Post(L"mock first show", [&window, &ran] {
    window.Show();
    ran = true;
  });
  ASSERT_TRUE(Pump([&ran] { return ran; }));
  ASSERT_EQ(dispatcher_.stalled().size(), 2U);
  EXPECT_EQ(dispatcher_.stalled().at(0).name, L"first show message");
  EXPECT_GE(dispatcher_.stalled().at(0).counted(), kStall);
  const Stall& task = dispatcher_.stalled().at(1);
  EXPECT_EQ(task.name, L"mock first show");
  EXPECT_FALSE(task.shows.empty());
  EXPECT_EQ(Listed(task), task.left_out);
  EXPECT_FALSE(ListsAnyOf(task, dispatcher_.stalled().at(0)))
      << "the handler's time is not listed as left out";
  EXPECT_GE(task.counted(), kStall);
  EXPECT_EQ(log_.Count(L"WARN UI task first show message took "), 1U);
}

// A first show inside a handler of another window's first show is left out once: the task's own
// 150 ms after the shows still counts in full.
TEST_F(Win32DispatcherTest, ANestedFirstShowIsLeftOutOnce) {
  const wil::unique_hhook hook(
      SetWindowsHookExW(WH_CALLWNDPROC, &SlowHookedShow, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(hook);
  ShowTestWindow inner(dispatcher_, kHookedClass, false);
  ShowTestWindow outer(dispatcher_, L"QInternalsOuterShowTest", false, &inner);
  ASSERT_TRUE(inner.Open());
  ASSERT_TRUE(outer.Open());
  bool ran = false;
  dispatcher_.Post(L"mock nested show", [&outer, &ran] {
    outer.Show();
    Spin(kStall);
    ran = true;
  });
  ASSERT_TRUE(Pump([&ran] { return ran; }));
  ASSERT_EQ(dispatcher_.stalled().size(), 1U);
  const Stall& stall = dispatcher_.stalled().at(0);
  EXPECT_EQ(stall.name, L"mock nested show");
  EXPECT_EQ(Listed(stall), stall.left_out) << "the inner show is listed once";
  EXPECT_GE(stall.left_out, kStall);
  EXPECT_GE(stall.counted(), kStall);
}

// A first show started directly inside another (from a hook, no QInternals handler between): the
// 150 ms handler inside the inner show still counts in the task that showed the outer window.
TEST_F(Win32DispatcherTest, AHandlerInAShowInsideAShowCounts) {
  const wil::unique_hhook hook(
      SetWindowsHookExW(WH_CALLWNDPROC, &ShowFromHook, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(hook);
  ShowTestWindow inner(dispatcher_, L"QInternalsSlowInnerShowTest", true);
  ShowTestWindow outer(dispatcher_, kNestingClass, false);
  ASSERT_TRUE(inner.Open());
  ASSERT_TRUE(outer.Open());
  HookedInner() = &inner;
  bool ran = false;
  dispatcher_.Post(L"mock show in a hook", [&outer, &ran] {
    outer.Show();
    ran = true;
  });
  ASSERT_TRUE(Pump([&ran] { return ran; }));
  HookedInner() = nullptr;
  ASSERT_EQ(dispatcher_.stalled().size(), 2U);
  EXPECT_EQ(dispatcher_.stalled().at(0).name, L"first show message");
  const Stall& task = dispatcher_.stalled().at(1);
  EXPECT_EQ(task.name, L"mock show in a hook");
  EXPECT_GE(task.counted(), kStall);
  EXPECT_EQ(Listed(task), task.left_out);
  EXPECT_FALSE(ListsAnyOf(task, dispatcher_.stalled().at(0)));
}

TEST_F(Win32DispatcherTest, CloseDropsQueuedAndLaterTasks) {
  int ran = 0;
  dispatcher_.Post(L"mock task", [&ran] { ++ran; });
  dispatcher_.Close();
  dispatcher_.Post(L"mock task", [&ran] { ++ran; });
  dispatcher_.Defer(L"mock", [&ran] { ++ran; });
  EXPECT_EQ(dispatcher_.After(milliseconds(1), L"mock", [&ran] { ++ran; }), 0U);
  PumpFor(kAfterTimers);
  EXPECT_EQ(ran, 0);
}

TEST_F(Win32DispatcherTest, DeferAndAfterRunFromTheirOwnMessages) {
  std::vector<int> order;
  dispatcher_.Defer(L"mock", [&order, this] {
    order.push_back(1);
    // Deferred from a deferred task: the next message.
    dispatcher_.Defer(L"mock", [&order] { order.push_back(3); });
  });
  dispatcher_.Defer(L"mock", [&order] { order.push_back(2); });
  const std::uintptr_t canceled =
      dispatcher_.After(kShortTimer, L"mock", [&order] { order.push_back(kCanceledMark); });
  dispatcher_.Cancel(canceled);
  static_cast<void>(
      dispatcher_.After(kLaterTimer, L"mock", [&order] { order.push_back(kTimerMark); }));
  ASSERT_TRUE(Pump([&order] { return order.size() == 4; }));
  EXPECT_EQ(order, (std::vector<int>{1, 2, 3, 4}));
  PumpFor(kAfterTimers);
  EXPECT_EQ(order.size(), 4U) << "the canceled timer never runs";
}

// A value a later message replaces before the queue empties: Pump, which checks once the queue is
// empty, misses it, and PumpEach sees it.
TEST_F(Win32DispatcherTest, PumpEachSeesAValueALaterMessageReplaces) {
  int value = 0;
  const auto replaced = [&value, this] {
    value = 1;
    dispatcher_.Defer(L"mock", [&value] { value = 2; });  // The next message.
  };
  dispatcher_.Defer(L"mock", replaced);
  EXPECT_FALSE(Pump([&value] { return value == 1; }, kAfterTimers));
  EXPECT_EQ(value, 2);
  value = 0;
  dispatcher_.Defer(L"mock", replaced);
  EXPECT_TRUE(PumpEach([&value] { return value == 1; }));
  EXPECT_TRUE(Pump([&value] { return value == 2; }));
}

// With its window gone no timer starts: the task is dropped, with one ERROR line.
TEST_F(Win32DispatcherTest, AnAfterWithoutATimerIsLoggedOnce) {
  ASSERT_NE(DestroyWindow(dispatcher_.window()), 0);
  int ran = 0;
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(dispatcher_.After(milliseconds(1), L"mock timer", [&ran] { ++ran; }), 0U);
  }
  EXPECT_EQ(log_.Count(L"ERROR UI task mock timer: no timer"), 1U);
  EXPECT_EQ(ran, 0);
}

// Records every line and posts a task to the dispatcher for each ERROR, as the warning listener of
// the new-warnings marker does.
class PostingLogSink final : public LogSink {
 public:
  [[nodiscard]] bool Enabled(LogLevel /*level*/) const noexcept override { return true; }
  void Write(LogLevel level, std::wstring_view component,
             std::wstring_view message) noexcept override {
    lines_.Write(level, component, message);
    if (level == LogLevel::kError && dispatcher_ != nullptr) {
      dispatcher_->Post(L"mock task", [this] { ++delivered_; });
    }
  }
  void set_dispatcher(Win32Dispatcher* dispatcher) noexcept { dispatcher_ = dispatcher; }
  [[nodiscard]] std::size_t Count(std::wstring_view text) { return lines_.Count(text); }
  [[nodiscard]] int delivered() const noexcept { return delivered_; }

 private:
  test_support::RecordingLogSink lines_;
  Win32Dispatcher* dispatcher_ = nullptr;
  int delivered_ = 0;
};

// The message queue at its quota: Defer posts nothing and the dispatcher stays open. Once the queue
// is drained, its line, whose listener posts, and the waiting tasks come with no other Defer.
TEST(Win32DispatcherQuotaTest, ADeferOnAFullQueueIsLoggedOnceAndClosesNothing) {
  constexpr int kMostMessages = 100000;  // The default quota is 10,000.
  PostingLogSink log;
  Win32Dispatcher dispatcher(log);
  log.set_dispatcher(&dispatcher);
  int posted = 0;
  while (posted < kMostMessages && PostMessageW(dispatcher.window(), WM_NULL, 0, 0) != 0) {
    ++posted;
  }
  ASSERT_LT(posted, kMostMessages) << "no message quota";
  int ran = 0;
  dispatcher.Defer(L"mock first", [&ran] { ++ran; });
  dispatcher.Defer(L"mock second", [&ran] { ++ran; });
  EXPECT_EQ(log.Count(L"ERROR"), 0U) << "written into the full queue";
  ASSERT_TRUE(Pump([&log, &ran] { return ran == 2 && log.delivered() == 1; }));
  EXPECT_EQ(log.Count(L"ERROR UI task mock first: not posted"), 1U);
  bool later = false;
  dispatcher.Post(L"mock task", [&later] { later = true; });
  dispatcher.Defer(L"mock third", [&ran] { ++ran; });
  ASSERT_TRUE(Pump([&later, &ran] { return later && ran == 3; }));
  EXPECT_EQ(log.Count(L"ERROR"), 1U);
}

// An exception out of a window message stops in the window procedure: logged, and the message
// answered by DefWindowProcW.
TEST_F(Win32DispatcherTest, AThrowingWindowMessageIsLoggedAndAnswered) {
  ThrowingWindow window(dispatcher_);
  ASSERT_TRUE(window.Open());
  EXPECT_EQ(SendMessageW(window.hwnd(), WM_APP, 0, 0), 0);
  EXPECT_EQ(log_.Count(L"window message failed: mock failure"), 1U);
}

}  // namespace
}  // namespace qi::ui::test
