// Win32Dispatcher's UiSpan bookkeeping and the stall record's span list.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

using Clock = Stall::Clock;

void Win32Dispatcher::SpanStarted(UiSpan& span) noexcept {
  // Directly inside a first show nothing is recorded: the task below adds the show to its
  // left-out time only at ShowEnded, so the span would count the show.
  if (frames_.empty() || frames_.back().show) {
    return;
  }
  Frame& task = frames_.back();
  span.frame_ = frames_.size() - 1;
  span.outer_ = std::exchange(task.open_span, &span);
  span.left_out_ = task.left_out;
  span.start_ = Clock::now();
}

void Win32Dispatcher::SpanEnded(UiSpan& span) noexcept {
  if (span.frame_ >= frames_.size()) {
    return;  // Outside every task.
  }
  Frame& frame = *std::next(frames_.begin(), static_cast<std::ptrdiff_t>(span.frame_));
  if (frame.open_span != &span) {
    return;
  }
  const Clock::time_point end = Clock::now();
  frame.open_span = span.outer_;
  const Clock::duration own =
      std::max((end - span.start_) - (frame.left_out - span.left_out_), Clock::duration::zero());
  if (span.outer_ != nullptr) {
    span.outer_->inner_ += own;
  }
  const Clock::duration time = std::max(own - span.inner_, Clock::duration::zero());
  const std::wstring_view name = span.name_.view();
  const std::span named = std::span(frame.spans).first(frame.span_names);
  const auto found = std::ranges::find(named, name, &Frame::SpanTime::first);
  if (found != named.end()) {
    found->second += time;
  } else if (frame.span_names < kSpansKept) {
    *std::next(frame.spans.begin(), static_cast<std::ptrdiff_t>(frame.span_names)) = {name, time};
    ++frame.span_names;
  } else {
    ++frame.spans_dropped;
  }
}

void Win32Dispatcher::ListSpans(const Frame& task, std::chrono::milliseconds counted,
                                Stall& stall) {
  stall.spanned = task.span_names > 0 || task.spans_dropped > 0;
  stall.spans_dropped = task.spans_dropped;
  Clock::duration spanned{};
  for (const auto& [name, time] : std::span(task.spans).first(task.span_names)) {
    spanned += time;
    if (time > kSpanListed) {
      stall.spans.push_back({.name = std::wstring(name),
                             .time = std::chrono::duration_cast<std::chrono::milliseconds>(time)});
    }
  }
  std::ranges::stable_sort(stall.spans, std::ranges::greater{}, &StallSpan::time);
  stall.other = std::max(counted - std::chrono::duration_cast<std::chrono::milliseconds>(spanned),
                         std::chrono::milliseconds::zero());
}

std::wstring Stall::SpansText() const {
  if (!spanned) {
    return {};
  }
  std::wstring text;
  for (const StallSpan& span : spans) {
    text.append(std::format(L"{} {} ms, ", span.name, span.time.count()));
  }
  text.append(std::format(L"other {} ms", other.count()));
  if (spans_dropped > 0) {
    text.append(std::format(L" (with {} spans past {} names)", spans_dropped, kSpansKept));
  }
  return text;
}

}  // namespace qi::ui
