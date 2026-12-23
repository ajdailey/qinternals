// What OpenRealTimeTrace asks of OpenTraceW. The calls themselves are in the admin lane.

#include "qi/native/etw_calls.h"

#include <gtest/gtest.h>
#include <windows.h>
// evntrace.h and evntcons.h need windows.h first.
#include <evntcons.h>
#include <evntrace.h>

#include <cstddef>
#include <cstring>
#include <span>
#include <string>

#include "etw_trace_logfile.h"

namespace qi::native {
namespace {

class NoSink final : public EtwEventSink {
 public:
  void OnEvent(const EtwEvent& /*event*/) noexcept override {}
};

// Without the raw flag every event time is a FILETIME, which no performance counter value reaches.
TEST(EtwCallsTest, ARealTimeTraceKeepsTheSessionsClock) {
  NoSink sink;
  std::wstring name = L"QInternals-Test";
  const EVENT_TRACE_LOGFILEW logfile = detail::RealTimeLogfile(name, sink);
  ULONG mode = 0;  // Copied out: a member of an anonymous union.
  std::memcpy(&mode,
              std::as_bytes(std::span(&logfile, 1))
                  .subspan(offsetof(EVENT_TRACE_LOGFILEW, ProcessTraceMode), sizeof(mode))
                  .data(),
              sizeof(mode));
  EXPECT_EQ(mode,
            static_cast<ULONG>(PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD |
                               PROCESS_TRACE_MODE_RAW_TIMESTAMP));
  EXPECT_EQ(logfile.LoggerName, name.data());
  EXPECT_EQ(logfile.Context, static_cast<EtwEventSink*>(&sink));
}

}  // namespace
}  // namespace qi::native
