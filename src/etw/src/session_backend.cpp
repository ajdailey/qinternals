#include "qi/etw/session_backend.h"

#include <expected>
#include <memory>
#include <utility>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/elevation.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

class SystemTraceSession final : public TraceSession {
 public:
  explicit SystemTraceSession(Session session) : session_(std::move(session)) {}

  Result<std::shared_ptr<TraceSource>> Open(std::shared_ptr<native::EtwEventSink> sink) override {
    return OpenRealTimeSource(session_.name(), std::move(sink));
  }
  Result<void> EnableProviders() override { return session_.EnableProviders(); }
  Result<native::EtwLosses> Losses() override { return session_.Losses(); }
  void Stop() noexcept override { session_.Stop(); }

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

std::unique_ptr<SessionBackend> MakeSystemSessionBackend() {
  return std::make_unique<SystemSessionBackend>();
}

}  // namespace qi::etw
