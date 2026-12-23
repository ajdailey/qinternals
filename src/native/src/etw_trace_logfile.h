#pragma once

#include <windows.h>
// evntrace.h and evntcons.h need windows.h first.
#include <evntcons.h>
#include <evntrace.h>

#include <string>

#include "qi/native/etw_calls.h"

namespace qi::native::detail {

// What OpenRealTimeTrace gives OpenTraceW: a real-time trace of the session `name` that calls
// `sink` for each event. Event times stay in the session's clock, the query performance counter
// (PROCESS_TRACE_MODE_RAW_TIMESTAMP): without that flag ProcessTrace converts them to system time.
// The result views `name` and `sink`. For OpenRealTimeTrace and its tests.
[[nodiscard]] EVENT_TRACE_LOGFILEW RealTimeLogfile(std::wstring& name, EtwEventSink& sink);

}  // namespace qi::native::detail
