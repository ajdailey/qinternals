#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/log_sink.h"
#include "qi/workers/dispatcher.h"

namespace qi::ui {

namespace detail {
// The dispatcher window's procedure.
// No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser stops at
// CALLBACK in some definitions.
LRESULT DispatcherProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
}  // namespace detail

// How long one wake runs posted tasks before it yields the message loop.
inline constexpr std::chrono::milliseconds kDrainBudget{30};
// A UI task longer than this, less the time left out of it (Stall), is a stall.
inline constexpr std::chrono::milliseconds kStallThreshold{100};
// stalled() keeps the first this many stalls.
inline constexpr std::size_t kStallsKept = 32;
// A stall lists the UiSpans longer than this.
inline constexpr std::chrono::milliseconds kSpanListed{5};
// A UI task keeps the time of this many span names; a span under another name is dropped and
// counted, and its time stays in Stall::other.
inline constexpr std::size_t kSpansKept = 32;

// One UiSpan name's time in a stalled task: the spans under that name less the spans inside them
// and the time left out inside them.
struct StallSpan {
  std::wstring name;
  std::chrono::milliseconds time{};
};

class UiSpan;

// One stalled UI task. `left_out` is the time of the first ShowWindow calls of top-level windows
// inside it (Window::ShowTopLevel) less the counted time of the UI tasks inside them, which
// counts. `shows` lists that left-out time as start and end pairs: each show's span less the
// spans of the UI tasks inside it.
struct Stall {
  using Clock = std::chrono::steady_clock;
  using Span = std::pair<Clock::time_point, Clock::time_point>;

  std::wstring name;
  Clock::time_point start;
  Clock::time_point end;
  Clock::duration left_out{};
  std::vector<Span> shows;
  // The task ran a UiSpan: `spans` lists those over kSpanListed, longest first, and `other` is
  // counted() less every span's time.
  bool spanned = false;
  std::vector<StallSpan> spans;
  std::chrono::milliseconds other{};
  std::size_t spans_dropped = 0;  // Spans past kSpansKept names, in `other`.

  // The task's time less `left_out`: what the stall check compares with kStallThreshold.
  [[nodiscard]] std::chrono::milliseconds counted() const noexcept;
  // `spans` and `other` as text ("a 210 ms, b 40 ms, other 12 ms"); empty unless `spanned`.
  [[nodiscard]] std::wstring SpansText() const;
};

// The name a UI task is timed under.
using TaskName = workers::TaskName;

// The Dispatcher of qinternals.exe: a message-only window on the UI thread. Post, from any
// thread, queues the task and posts WM_APP + 1 unless a wake is pending; the window runs queued
// tasks in order for at most kDrainBudget per wake and posts another wake for the rest, so a
// burst of results yields to input and painting. Every task, deferred task and timer is timed as
// one UI task (UiTask) under the TaskName the caller gives. After Close, or once the window is
// gone, every queued and later task is dropped; a wake that cannot be posted (the message quota)
// closes it with one ERROR line. Defer and After queue UI work from the UI thread itself: work a
// controller call starts runs from its own message, never inside that call. A task that throws is
// logged at ERROR (Failed).
class Win32Dispatcher final : public workers::Dispatcher {
 public:
  // Creates the message-only window on the calling thread, which runs the message loop. Throws
  // std::system_error when the window cannot be created. `log` outlives the dispatcher.
  explicit Win32Dispatcher(LogSink& log);
  Win32Dispatcher(const Win32Dispatcher&) = delete;
  Win32Dispatcher& operator=(const Win32Dispatcher&) = delete;
  Win32Dispatcher(Win32Dispatcher&&) = delete;
  Win32Dispatcher& operator=(Win32Dispatcher&&) = delete;
  // Destroys the window; on the UI thread.
  ~Win32Dispatcher() override;

  void Post(TaskName name, workers::DispatchTask task) override;
  void Close() noexcept override;

  // UI thread: runs `task` from the next turn of the message loop (WM_APP + 4). When the message
  // cannot be posted (the message quota), it runs from a timer once the queue is empty, and the
  // first time is logged at ERROR then. With no timer either, `task` waits for the next Defer.
  void Defer(TaskName name, workers::DispatchTask task);
  // UI thread: runs `task` once, `delay` from now, from a UI timer; returns its id for Cancel. 0,
  // with `task` dropped, once closed or when no timer starts, the first time logged at ERROR.
  std::uintptr_t After(std::chrono::milliseconds delay, TaskName name, workers::DispatchTask task);
  // UI thread: drops a task After queued; an id already run or canceled is ignored.
  void Cancel(std::uintptr_t id);

  // UI thread, through UiTask: a UI task starts now; returns the mark TaskEnded takes.
  [[nodiscard]] std::size_t TaskStarted() noexcept;
  // UI thread, through UiTask: the task named `name` that TaskStarted returned `mark` for ends
  // now. Its counted() time over kStallThreshold is a stall: logged at WARN, counted and kept for
  // stalled(). A task over kStallThreshold in all and within it counted is logged at DEBUG.
  void TaskEnded(std::wstring_view name, std::size_t mark) noexcept;
  // UI thread, through Window::ShowTopLevel: a first ShowWindow starts now; returns the mark
  // ShowEnded takes. Until it ends, showing() is true.
  [[nodiscard]] std::size_t ShowStarted() noexcept;
  // UI thread: the first show ShowStarted returned `mark` for ends now. The UI task it ran in
  // leaves out its time less the counted time of the UI tasks inside it, those inside a show
  // nested directly in it included.
  void ShowEnded(std::size_t mark) noexcept;
  // UI thread: a first show is the innermost timed call running (ShowMessageTask).
  [[nodiscard]] bool showing() const noexcept;
  // Inside a catch block: logs the exception `task` threw at ERROR.
  void Failed(std::wstring_view task) noexcept;
  [[nodiscard]] std::uint64_t stalls() const noexcept { return stalls_.load(); }
  // The longest counted() time of any UI task.
  [[nodiscard]] std::chrono::milliseconds longest() const noexcept;
  // UI thread: the first kStallsKept stalls.
  [[nodiscard]] const std::vector<Stall>& stalled() const noexcept { return stalled_; }

  [[nodiscard]] HWND window() const noexcept { return window_; }
  [[nodiscard]] LogSink& log() const noexcept { return *log_; }

 private:
  friend LRESULT detail::DispatcherProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
  friend class UiSpan;
  void Drain();
  void RunDeferred();
  void RunTimer(std::uintptr_t id);
  // Closes the dispatcher after a failed wake post, logging it once.
  void WakeFailed(DWORD error) noexcept;
  // UI thread: logs that `task` was not scheduled, unless `logged`, which it sets.
  void NotScheduled(bool& logged, std::wstring_view what, TaskName task, DWORD error) noexcept;

  // A task and the name it is timed under.
  using Named = std::pair<TaskName, workers::DispatchTask>;

  LogSink* log_;
  HWND window_ = nullptr;
  std::mutex mutex_;  // Guards queue_; held for no call.
  std::deque<Named> queue_;
  std::atomic<bool> pending_{false};
  std::atomic<bool> closed_{false};
  std::atomic<bool> wake_failed_{false};
  std::atomic<std::uint64_t> stalls_{0};
  std::atomic<std::int64_t> longest_ms_{0};
  // UI thread only.
  std::deque<Named> deferred_;
  bool defer_posted_ = false;                                // A message or a timer runs deferred_.
  std::optional<std::pair<TaskName, DWORD>> defer_failure_;  // The timer logs it.
  bool defer_failed_ = false;                                // Logged.
  bool timer_failed_ = false;                                // Logged.
  std::map<std::uintptr_t, Named> timers_;
  std::vector<Stall> stalled_;
  std::uintptr_t next_timer_ = 2;  // 1 is the timer of Defer.

  // A UI task or a first show running on the UI thread.
  struct Frame {
    bool show = false;
    Stall::Clock::time_point start;
    // A task: the time left out of it so far.
    Stall::Clock::duration left_out{};
    // A show: the counted time of the UI tasks directly inside it, and their spans.
    Stall::Clock::duration handled{};
    std::vector<Stall::Span> handlers;
    // The left-out time inside it as spans (Stall::shows); for a show, only that inside its
    // handlers.
    std::vector<Stall::Span> shows;
    // A task: each UiSpan name's time, the spans dropped past kSpansKept names, and the innermost
    // open span.
    using SpanTime = std::pair<std::wstring_view, Stall::Clock::duration>;
    std::array<SpanTime, kSpansKept> spans{};
    std::size_t span_names = 0;
    std::size_t spans_dropped = 0;
    UiSpan* open_span = nullptr;
  };
  // Pushes a frame starting now; returns its index, or SIZE_MAX when out of memory.
  [[nodiscard]] std::size_t Push(bool show) noexcept;
  // UiSpan: `span` starts now in the innermost task frame, or in none outside every task.
  void SpanStarted(UiSpan& span) noexcept;
  // UiSpan: `span` ends now; its time less the spans inside it is added under its name.
  void SpanEnded(UiSpan& span) noexcept;
  // Lists `task`'s spans in `stall`, whose counted time is `counted`.
  static void ListSpans(const Frame& task, std::chrono::milliseconds counted, Stall& stall);

  // The UI tasks and first shows running, nested through sent messages, innermost last.
  std::vector<Frame> frames_;
};

// Times one UI task from construction to destruction (Win32Dispatcher::TaskEnded): a window
// procedure wraps each message it handles in one. Not for a message that runs a modal loop (a
// menu, a window drag), whose time is the user's.
class UiTask {
 public:
  UiTask(Win32Dispatcher& dispatcher, TaskName name) noexcept
      : dispatcher_(&dispatcher), name_(name), mark_(dispatcher.TaskStarted()) {}
  UiTask(const UiTask&) = delete;
  UiTask& operator=(const UiTask&) = delete;
  UiTask(UiTask&&) = delete;
  UiTask& operator=(UiTask&&) = delete;
  ~UiTask() { dispatcher_->TaskEnded(name_.view(), mark_); }

 private:
  Win32Dispatcher* dispatcher_;
  TaskName name_;
  std::size_t mark_;
};

// Times a step of the running UI task, from construction to destruction, for the stall record
// (Stall::spans): the span's time less the spans inside it and the time left out inside it. Outside
// every UI task, or directly inside a first show, nothing. Costs two clock reads; a step's name is
// a string literal.
class UiSpan {
 public:
  UiSpan(Win32Dispatcher& dispatcher, TaskName name) noexcept
      : dispatcher_(&dispatcher), name_(name) {
    dispatcher.SpanStarted(*this);
  }
  UiSpan(const UiSpan&) = delete;
  UiSpan& operator=(const UiSpan&) = delete;
  UiSpan(UiSpan&&) = delete;
  UiSpan& operator=(UiSpan&&) = delete;
  ~UiSpan() { dispatcher_->SpanEnded(*this); }

 private:
  friend class Win32Dispatcher;
  Win32Dispatcher* dispatcher_;
  TaskName name_;
  // The task frame's index; the maximum outside every task.
  std::size_t frame_ = std::numeric_limits<std::size_t>::max();
  UiSpan* outer_ = nullptr;  // The span it runs in.
  Stall::Clock::time_point start_;
  Stall::Clock::duration left_out_{};  // The frame's left-out time at the start.
  Stall::Clock::duration inner_{};     // The time of the spans directly inside it.
};

// Times one message a QInternals window or subclass procedure handles as a UI task ("first show
// message") while a first show is the innermost timed call, so that code keeps the stall limit
// and its time counts in the enclosing task; otherwise nothing.
class ShowMessageTask {
 public:
  explicit ShowMessageTask(Win32Dispatcher& dispatcher) noexcept {
    if (dispatcher.showing()) {
      task_.emplace(dispatcher, TaskName(L"first show message"));
    }
  }

 private:
  std::optional<UiTask> task_;
};

}  // namespace qi::ui
