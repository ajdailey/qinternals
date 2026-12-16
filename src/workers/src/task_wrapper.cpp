#include "task_wrapper.h"

#include <exception>
#include <format>
#include <mutex>
#include <optional>
#include <string>

#include "qi/common/exception_text.h"
#include "qi/native/threads.h"

namespace qi::workers::detail {
namespace {

void Run(TaskBody& body, const std::stop_token& stop, bool background) {
  if (background) {
    const native::BackgroundModeScope scope;
    body(stop);
  } else {
    body(stop);
  }
}

}  // namespace

void RunTask(Operation& operation, TaskBody& body, bool background, StoppedBefore stopped,
             LogSink& log) noexcept {
  const std::stop_token stop = operation.source.get_token();
  if (stopped == StoppedBefore::kSkip && stop.stop_requested()) {
    operation.status.store(OperationStatus::kCanceled);
    return;
  }
  operation.status.store(OperationStatus::kRunning);
  try {
    Run(body, stop, background);
    operation.status.store(stop.stop_requested() ? OperationStatus::kCanceled
                                                 : OperationStatus::kSucceeded);
  } catch (...) {
    try {
      std::wstring text = CurrentExceptionText();
      if (log.Enabled(LogLevel::kError)) {
        log.Write(LogLevel::kError, kLogComponent,
                  std::format(L"task {} failed: {}", operation.name, text));
      }
      const std::scoped_lock lock(operation.failure_mutex);
      operation.failure = std::move(text);
    } catch (...) {
      // Out of memory while recording the text: the status alone records the failure.
      operation.status.store(OperationStatus::kFailed);
      return;
    }
    operation.status.store(OperationStatus::kFailed);
  }
}

}  // namespace qi::workers::detail
