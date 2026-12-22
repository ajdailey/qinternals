#include <expected>
#include <memory>
#include <stop_token>
#include <utility>

#include "qi/capture/capture_sessions.h"
#include "qi/capture/open_objects.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/consumer.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/elevation.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {
namespace {

class SystemCaptureSession final : public CaptureSession {
 public:
  explicit SystemCaptureSession(etw::Session session) : session_(std::move(session)) {}

  Result<std::shared_ptr<etw::TraceSource>> Open(
      std::shared_ptr<native::EtwEventSink> sink) override {
    return etw::OpenRealTimeSource(session_.name(), std::move(sink));
  }
  Result<void> EnableProviders() override { return session_.EnableProviders(); }
  Result<native::EtwLosses> Losses() override { return session_.Losses(); }
  void Stop() noexcept override { session_.Stop(); }

 private:
  etw::Session session_;
};

class SystemCaptureBackend final : public CaptureBackend {
 public:
  explicit SystemCaptureBackend(std::unique_ptr<OpenObjectSource> open_objects)
      : open_objects_(std::move(open_objects)) {}

  bool Elevated() override {
    const Result<native::Elevation> elevation = native::QueryElevation();
    return elevation && elevation->elevated;
  }

  OpenObjects ReadOpenObjects(const std::stop_token& stop) override {
    return open_objects_->Read(stop);
  }

  Result<std::unique_ptr<CaptureSession>> Start(const etw::SessionSpec& spec) override {
    const Result<ProcessKey> owner = etw::ThisProcessKey();
    if (!owner) {
      return std::unexpected(owner.error());
    }
    Result<etw::Session> session = etw::Session::Start(spec, *owner);
    if (!session) {
      return std::unexpected(session.error());
    }
    return std::make_unique<SystemCaptureSession>(*std::move(session));
  }

  Result<void> StopByName(const etw::SessionSpec& spec) override {
    const Result<ProcessKey> owner = etw::ThisProcessKey();
    if (!owner) {
      return std::unexpected(owner.error());
    }
    return native::StopSessionByName(etw::SessionName(spec.kind, *owner));
  }

  etw::LayoutLookup Layouts() override { return native::QueryEventLayout; }

 private:
  std::unique_ptr<OpenObjectSource> open_objects_;
};

}  // namespace

std::unique_ptr<CaptureBackend> MakeSystemCaptureBackend(
    std::unique_ptr<OpenObjectSource> open_objects) {
  return std::make_unique<SystemCaptureBackend>(std::move(open_objects));
}

}  // namespace qi::capture
