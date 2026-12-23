#include "qi/etw/session_backend.h"

#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/common/process_key.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/elevation.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorNotRunning = 4201;  // ERROR_WMI_INSTANCE_NOT_FOUND

class SystemTraceSession final : public TraceSession {
 public:
  explicit SystemTraceSession(Session session) : session_(std::move(session)) {}

  Result<std::shared_ptr<TraceSource>> Open(std::shared_ptr<native::EtwEventSink> sink) override {
    return OpenRealTimeSource(session_.name(), std::move(sink));
  }
  Result<std::optional<Error>> EnableProviders() override { return session_.EnableProviders(); }
  Result<void> Flush() override { return session_.Flush(); }
  Result<void> EnableFilterEvents() override { return session_.EnableFilterEvents(); }
  Result<native::EtwLosses> Losses() override { return session_.Losses(); }
  Result<native::EtwLosses> Stop() override { return session_.Stop(); }
  Result<void> StopByName() override { return session_.StopByName(); }

 private:
  Session session_;
};

class SystemSessionBackend final : public SessionBackend {
 public:
  bool Elevated() override {
    const Result<native::Elevation> elevation = native::QueryElevation();
    return elevation && elevation->elevated;
  }

  Result<std::unique_ptr<TraceSession>> Start(const SessionSpec& spec) override {
    const Result<ProcessKey> owner = ThisProcessKey();
    if (!owner) {
      return std::unexpected(owner.error());
    }
    Result<Session> session = Session::Start(spec, *owner);
    if (!session) {
      return std::unexpected(session.error());
    }
    return std::make_unique<SystemTraceSession>(*std::move(session));
  }

  Result<void> StopByName(const SessionSpec& spec) override {
    const Result<ProcessKey> owner = ThisProcessKey();
    if (!owner) {
      return std::unexpected(owner.error());
    }
    return native::StopSessionByName(SessionName(spec.kind, *owner));
  }
};

}  // namespace

std::optional<native::EtwLosses> StopSession(TraceSession& session, std::wstring_view kind,
                                             LogSink& log, std::wstring_view component) noexcept {
  try {
    const Result<native::EtwLosses> stopped = session.Stop();
    if (stopped) {
      return *stopped;
    }
    if (stopped.error().code() != kErrorNotRunning) {
      const Result<void> by_name = session.StopByName();
      log.Write(LogLevel::kWarn, component,
                std::format(L"{} session: {}; stop by name: {}", kind, stopped.error().ToString(),
                            by_name ? std::wstring(L"done") : by_name.error().ToString()));
    }
    return std::nullopt;
  } catch (...) {
    return std::nullopt;  // Out of memory in the texts: the session's destructor stops it.
  }
}

std::unique_ptr<SessionBackend> MakeSystemSessionBackend() {
  return std::make_unique<SystemSessionBackend>();
}

}  // namespace qi::etw
