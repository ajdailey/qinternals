#pragma once

#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

#include "operation.h"
#include "qi/common/log_sink.h"

namespace qi::workers::detail {

// The component name on the lines Workers logs.
inline constexpr std::wstring_view kLogComponent = L"workers";

using TaskBody = std::move_only_function<void(std::stop_token)>;

// Runs `body` for `operation`: skipped (kCanceled) when a stop was requested before it starts;
// kSucceeded when it returns, kCanceled when it returns after a stop request, kFailed when it
// throws, with the exception's text recorded and logged at ERROR. No exception leaves.
// `background` runs it in THREAD_MODE_BACKGROUND.
void RunTask(Operation& operation, TaskBody& body, bool background, LogSink& log) noexcept;

}  // namespace qi::workers::detail
