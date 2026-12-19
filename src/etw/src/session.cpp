#include "qi/etw/session.h"

#include <cstdint>
#include <expected>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/etw_owners.h"
#include "qi/native/processes.h"
#include "qi/native/system_info.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorAlreadyExists = 183;  // ERROR_ALREADY_EXISTS

}  // namespace

Result<Session> Session::Start(const SessionSpec& spec, const ProcessKey& owner) {
  const std::wstring name = SessionName(spec.kind, owner);
  Result<native::EtwSession> started = native::StartRealTimeSession(name);
  if (!started && started.error().code() == kErrorAlreadyExists) {
    if (Result<void> stopped = native::StopSessionByName(name); !stopped) {
      return std::unexpected(stopped.error());
    }
    started = native::StartRealTimeSession(name);
  }
  if (!started) {
    return std::unexpected(started.error());
  }
  return Session(*std::move(started), spec.providers);
}

Result<void> Session::EnableProviders() {
  for (const native::EtwProvider& provider : providers_) {
    if (Result<void> enabled = native::EnableProvider(session_, provider); !enabled) {
      Stop();
      return std::unexpected(enabled.error());
    }
  }
  return {};
}

Result<native::EtwLosses> Session::Losses() const { return native::QueryLosses(session_); }

void Session::Stop() noexcept { session_ = native::EtwSession(); }

Result<ProcessKey> ThisProcessKey() {
  const Result<native::ProcessTimes> times = native::ProcessHandle::Current().Times();
  if (!times) {
    return std::unexpected(times.error());
  }
  return ProcessKey{.pid = native::CurrentProcessId(), .create_time = times->create};
}

}  // namespace qi::etw
