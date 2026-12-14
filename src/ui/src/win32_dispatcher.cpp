#include "qi/ui/win32_dispatcher.h"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "qi/common/exception_text.h"
#include "qi/common/log_sink.h"

namespace qi::ui {
namespace {

constexpr UINT kWake = WM_APP + 1;
constexpr UINT kDeferred = WM_APP + 4;
constexpr const wchar_t* kClassName = L"QInternalsDispatcher";
// A mark no frame has: the call was not timed (out of memory at its start).
constexpr std::size_t kUntimed = std::numeric_limits<std::size_t>::max();

// The timer that stands in for a kDeferred message the full queue refused; After's ids start at 2.
constexpr std::uintptr_t kDeferTimer = 1;

using Clock = std::chrono::steady_clock;

[[nodiscard]] HWND CreateMessageWindow(Win32Dispatcher* owner, WNDPROC procedure) {
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const WNDCLASSEXW window_class{.cbSize = sizeof(WNDCLASSEXW),
                                 .style = 0,
                                 .lpfnWndProc = procedure,
                                 .cbClsExtra = 0,
                                 .cbWndExtra = 0,
                                 .hInstance = instance,
                                 .hIcon = nullptr,
                                 .hCursor = nullptr,
                                 .hbrBackground = nullptr,
                                 .lpszMenuName = nullptr,
                                 .lpszClassName = kClassName,
                                 .hIconSm = nullptr};
  if (RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                            "RegisterClassExW(QInternalsDispatcher)");
  }
  const HWND window =
      CreateWindowExW(0, kClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
  if (window == nullptr) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                            "CreateWindowExW(QInternalsDispatcher)");
  }
  SetWindowLongPtrW(window, GWLP_USERDATA, std::bit_cast<LONG_PTR>(owner));
  return window;
}

}  // namespace

Win32Dispatcher::Win32Dispatcher(LogSink& log)
    : log_(&log), window_(CreateMessageWindow(this, &detail::DispatcherProcedure)) {}

Win32Dispatcher::~Win32Dispatcher() {
  Close();
  SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
  static_cast<void>(DestroyWindow(window_));
}

void Win32Dispatcher::Post(TaskName name, workers::DispatchTask task) {
  if (closed_.load()) {
    return;
  }
  {
    const std::scoped_lock lock(mutex_);
    queue_.emplace_back(name, std::move(task));
  }
  if (!pending_.exchange(true) && PostMessageW(window_, kWake, 0, 0) == 0) {
    WakeFailed(GetLastError());
  }
}

void Win32Dispatcher::WakeFailed(DWORD error) noexcept {
  Close();  // Nothing drains again.
  if (wake_failed_.exchange(true) || !log_->Enabled(LogLevel::kError)) {
    return;
  }
  try {
    log_->Write(
        LogLevel::kError, L"ui",
        std::format(L"dispatcher wake not posted (error {}): every later UI task is dropped",
                    error));
  } catch (...) {
    return;  // Out of memory formatting the line: the dispatcher stays closed.
  }
}

void Win32Dispatcher::NotScheduled(bool& logged, std::wstring_view what, TaskName task,
                                   DWORD error) noexcept {
  if (std::exchange(logged, true) || !log_->Enabled(LogLevel::kError)) {
    return;
  }
  try {
    log_->Write(LogLevel::kError, L"ui",
                std::format(L"UI task {}: {} (error {})", task.view(), what, error));
  } catch (...) {
    return;  // Out of memory formatting the line.
  }
}

void Win32Dispatcher::Failed(std::wstring_view task) noexcept {
  try {
    log_->Write(LogLevel::kError, L"ui",
                std::format(L"{} failed: {}", task, CurrentExceptionText()));
  } catch (...) {
    return;  // Out of memory formatting the line.
  }
}

void Win32Dispatcher::Close() noexcept {
  closed_.store(true);
  try {
    std::deque<Named> dropped;
    {
      const std::scoped_lock lock(mutex_);
      dropped.swap(queue_);
    }
    // The dropped tasks are destroyed here, outside the lock: a Delivery releases its guard.
  } catch (...) {
    std::terminate();  // The mutex failed to lock: the queue is in an unknown state.
  }
}

void Win32Dispatcher::Defer(TaskName name, workers::DispatchTask task) {
  if (closed_.load()) {
    return;
  }
  deferred_.emplace_back(name, std::move(task));
  if (defer_posted_) {
    return;
  }
  defer_posted_ = PostMessageW(window_, kDeferred, 0, 0) != 0;
  if (defer_posted_) {
    return;
  }
  // The queue is full. A timer message needs no room in it and comes once it is empty.
  const DWORD error = GetLastError();
  defer_posted_ = SetTimer(window_, kDeferTimer, USER_TIMER_MINIMUM, nullptr) != 0;
  if (defer_posted_) {
    // Logged then, not here: the line's warning listener posts, which fails on the full queue too
    // and closes the dispatcher.
    defer_failure_.emplace(name, error);
  } else {
    NotScheduled(defer_failed_, L"not posted, waits for the next one", name, error);
  }
}

std::uintptr_t Win32Dispatcher::After(std::chrono::milliseconds delay, TaskName name,
                                      workers::DispatchTask task) {
  if (closed_.load()) {
    return 0;
  }
  const std::uintptr_t id = next_timer_++;
  if (SetTimer(window_, id, static_cast<UINT>(delay.count()), nullptr) == 0) {
    NotScheduled(timer_failed_, L"no timer, dropped", name, GetLastError());
    return 0;
  }
  timers_.emplace(id, Named(name, std::move(task)));
  return id;
}

void Win32Dispatcher::Cancel(std::uintptr_t id) {
  if (timers_.erase(id) > 0) {
    static_cast<void>(KillTimer(window_, id));
  }
}

std::chrono::milliseconds Stall::counted() const noexcept {
  return std::chrono::duration_cast<std::chrono::milliseconds>((end - start) - left_out);
}

std::size_t Win32Dispatcher::Push(bool show) noexcept {
  try {
    frames_.push_back(Frame{.show = show,
                            .start = Clock::now(),
                            .left_out = {},
                            .handled = {},
                            .handlers = {},
                            .shows = {},
                            .spans = {},
                            .span_names = 0,
                            .spans_dropped = 0,
                            .open_span = nullptr});
  } catch (const std::exception&) {
    return kUntimed;
  }
  return frames_.size() - 1;
}

std::size_t Win32Dispatcher::TaskStarted() noexcept { return Push(false); }

std::size_t Win32Dispatcher::ShowStarted() noexcept { return Push(true); }

bool Win32Dispatcher::showing() const noexcept { return !frames_.empty() && frames_.back().show; }

namespace {

// Appends `from` to `to`; out of memory, `to` is cleared: its spans are not listed, and the time
// they stand for stays left out.
void Append(std::vector<Stall::Span>& to, const std::vector<Stall::Span>& from) noexcept {
  try {
    to.insert(to.end(), from.begin(), from.end());
  } catch (const std::exception&) {
    to.clear();
  }
}

// `span` less `holes`, which lie inside it, appended to `to`.
void AppendGaps(std::vector<Stall::Span>& to, Stall::Span span,
                std::vector<Stall::Span> holes) noexcept {
  std::ranges::sort(holes);
  Stall::Clock::time_point from = span.first;
  try {
    for (const Stall::Span& hole : holes) {
      if (hole.first > from) {
        to.emplace_back(from, hole.first);
      }
      from = std::max(from, hole.second);
    }
    if (span.second > from) {
      to.emplace_back(from, span.second);
    }
  } catch (const std::exception&) {
    to.clear();
  }
}

}  // namespace

void Win32Dispatcher::ShowEnded(std::size_t mark) noexcept {
  if (frames_.empty() || mark != frames_.size() - 1) {
    return;  // Not timed.
  }
  const Clock::time_point end = Clock::now();
  Frame show = std::move(frames_.back());
  frames_.pop_back();
  if (frames_.empty()) {
    return;  // Outside any UI task nothing is timed.
  }
  Frame& parent = frames_.back();
  if (parent.show) {
    // A show directly inside another lies in its span; its handlers count in the outer one.
    parent.handled += show.handled;
    Append(parent.handlers, show.handlers);
    Append(parent.shows, show.shows);
    return;
  }
  parent.left_out += std::max((end - show.start) - show.handled, Clock::duration::zero());
  AppendGaps(parent.shows, {show.start, end}, std::move(show.handlers));
  Append(parent.shows, show.shows);
}

void Win32Dispatcher::TaskEnded(std::wstring_view name, std::size_t mark) noexcept {
  if (frames_.empty() || mark != frames_.size() - 1) {
    return;  // Not timed.
  }
  const Clock::time_point end = Clock::now();
  Frame task = std::move(frames_.back());
  frames_.pop_back();
  const Clock::duration total = end - task.start;
  if (!frames_.empty()) {
    Frame& parent = frames_.back();
    if (parent.show) {
      parent.handled += total - task.left_out;
      try {
        parent.handlers.emplace_back(task.start, end);
      } catch (const std::exception&) {
        parent.shows.clear();  // Out of memory: the show's left-out time is not listed.
      }
    } else {
      parent.left_out += task.left_out;
    }
    Append(parent.shows, task.shows);
  }
  const auto counted = std::chrono::duration_cast<std::chrono::milliseconds>(total - task.left_out);
  std::int64_t longest = longest_ms_.load();
  while (counted.count() > longest &&
         !longest_ms_.compare_exchange_weak(longest, counted.count())) {
  }
  if (total <= kStallThreshold) {
    return;
  }
  const bool stall = counted > kStallThreshold;
  if (stall) {
    ++stalls_;
  }
  // Only a stall is WARN, which raises the new-warnings marker; a long task whose first shows
  // bring it within the limit is DEBUG.
  const LogLevel level = stall ? LogLevel::kWarn : LogLevel::kDebug;
  try {
    Stall record{.name = std::wstring(name),
                 .start = task.start,
                 .end = end,
                 .left_out = task.left_out,
                 .shows = {},
                 .spanned = false,
                 .spans = {},
                 .other = {},
                 .spans_dropped = 0};
    if (stall) {
      ListSpans(task, counted, record);
    }
    if (log_->Enabled(level)) {
      const auto all = std::chrono::duration_cast<std::chrono::milliseconds>(total);
      std::wstring line =
          task.left_out == Clock::duration::zero()
              ? std::format(L"UI task {} took {} ms", name, all.count())
              : std::format(L"UI task {} took {} ms, {} ms counted (first ShowWindow left out)",
                            name, all.count(), counted.count());
      if (record.spanned) {
        line.append(L"; spans: ").append(record.SpansText());
      }
      log_->Write(level, L"ui", line);
    }
    if (stall && stalled_.size() < kStallsKept) {
      record.shows = std::move(task.shows);
      stalled_.push_back(std::move(record));
    }
  } catch (const std::exception&) {
    return;  // Out of memory formatting the line or keeping the stall: the stall stays counted.
  }
}

std::chrono::milliseconds Win32Dispatcher::longest() const noexcept {
  return std::chrono::milliseconds(longest_ms_.load());
}

void Win32Dispatcher::Drain() {
  pending_.store(false);
  const Clock::time_point start = Clock::now();
  while (!closed_.load()) {
    std::optional<Named> task;
    {
      const std::scoped_lock lock(mutex_);
      if (queue_.empty()) {
        return;
      }
      task.emplace(std::move(queue_.front()));
      queue_.pop_front();
    }
    {
      const UiTask timed(*this, task->first);
      try {
        task->second();
      } catch (...) {
        Failed(L"dispatched task");
      }
    }
    if (Clock::now() - start >= kDrainBudget) {
      break;
    }
  }
  bool more = false;
  {
    const std::scoped_lock lock(mutex_);
    more = !queue_.empty();
  }
  if (more && !closed_.load() && !pending_.exchange(true) &&
      PostMessageW(window_, kWake, 0, 0) == 0) {
    WakeFailed(GetLastError());
  }
}

void Win32Dispatcher::RunDeferred() {
  defer_posted_ = false;
  // Tasks deferred while these run wait for the next message.
  std::deque<Named> batch;
  batch.swap(deferred_);
  for (Named& task : batch) {
    if (closed_.load()) {
      return;
    }
    const UiTask timed(*this, task.first);
    try {
      task.second();
    } catch (...) {
      Failed(L"deferred task");
    }
  }
}

void Win32Dispatcher::RunTimer(std::uintptr_t id) {
  static_cast<void>(KillTimer(window_, id));
  if (id == kDeferTimer) {
    if (const auto failure = std::exchange(defer_failure_, std::nullopt)) {
      NotScheduled(defer_failed_, L"not posted, run from a timer", failure->first, failure->second);
    }
    RunDeferred();
    return;
  }
  const auto found = timers_.find(id);
  if (found == timers_.end()) {
    return;
  }
  Named task = std::move(found->second);
  timers_.erase(found);
  if (closed_.load()) {
    return;
  }
  const UiTask timed(*this, task.first);
  try {
    task.second();
  } catch (...) {
    Failed(L"timer task");
  }
}

namespace detail {

LRESULT DispatcherProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* self = std::bit_cast<Win32Dispatcher*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self != nullptr) {
    switch (message) {
      case kWake:
        self->Drain();
        return 0;
      case kDeferred:
        self->RunDeferred();
        return 0;
      case WM_TIMER:
        self->RunTimer(static_cast<std::uintptr_t>(wparam));
        return 0;
      default:
        break;
    }
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace detail

}  // namespace qi::ui
