#include "qi/etw/clean_stale.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/common/process_key.h"
#include "qi/etw/session_name.h"
#include "qi/native/elevation.h"
#include "qi/native/etw_calls.h"
#include "qi/native/processes.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER: no such PID.
constexpr std::wstring_view kComponent = L"etw";

class SystemSessionControl final : public SessionControl {
 public:
  Result<std::vector<std::wstring>> List() override { return native::ListSessionNames(); }
  Result<void> Stop(const std::wstring& name) override { return native::StopSessionByName(name); }
  bool Exists(const ProcessKey& owner) override {
    const Result<native::ProcessHandle> process =
        native::ProcessHandle::Open(owner.pid, native::ProcessAccess::kQueryLimited);
    if (!process) {
      return process.error().code() != kErrorInvalidParameter;
    }
    // A process another handle keeps open after its exit has an exit time: it is gone.
    const Result<native::ProcessTimes> times = process->Times();
    return !times || (times->create == owner.create_time && times->exit == 0);
  }
};

}  // namespace

StaleSessions CleanStale(SessionControl& control) {
  StaleSessions result;
  Result<std::vector<std::wstring>> names = control.List();
  if (!names) {
    result.failures.push_back(names.error());
    return result;
  }
  for (const std::wstring& name : *names) {
    const std::optional<SessionOwner> owner = ParseSessionName(name);
    if (!owner || control.Exists(owner->owner)) {
      continue;
    }
    if (Result<void> stopped = control.Stop(name); stopped) {
      result.stopped.push_back(name);
    } else {
      result.failures.push_back(stopped.error());
    }
  }
  return result;
}

void CleanStale(LogSink& log) {
  const Result<native::Elevation> elevation = native::QueryElevation();
  if (!elevation || !elevation->elevated) {
    return;
  }
  SystemSessionControl control;
  const StaleSessions cleaned = CleanStale(control);
  for (const std::wstring& name : cleaned.stopped) {
    log.Write(LogLevel::kInfo, kComponent, L"stale session stopped: " + name);
  }
  for (const Error& failure : cleaned.failures) {
    log.Write(LogLevel::kWarn, kComponent, L"stale sessions: " + failure.ToString());
  }
}

}  // namespace qi::etw
