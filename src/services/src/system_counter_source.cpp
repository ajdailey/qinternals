#include <cstdint>
#include <exception>
#include <expected>
#include <memory>
#include <optional>
#include <utility>

#include "network_counting.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/consumer.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/elevation.h"
#include "qi/native/etw_calls.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.

// Decodes each Kernel-Network event on the consumer thread. The first decode failure ends the
// counting: `ended` runs once and later events are dropped.
class DecodingSink final : public native::EtwEventSink {
 public:
  DecodingSink(CounterSink sink, CounterEnded ended)
      : schemas_(native::QueryEventLayout),
        decoder_(schemas_),
        sink_(std::move(sink)),
        ended_(std::move(ended)) {}

  void OnEvent(const native::EtwEvent& event) noexcept override {
    if (failed_) {
      return;
    }
    try {
      const Result<std::optional<etw::NetworkEvent>> decoded = decoder_.Decode(event);
      if (!decoded) {
        failed_ = true;
        ended_(decoded.error());
      } else if (*decoded) {
        sink_(**decoded);
      }
    } catch (const std::exception&) {
      failed_ = true;
      ended_(Error::Win32(kErrorOutOfMemory, L"network counters: " + CurrentExceptionText()));
    }
  }

 private:
  etw::SchemaCache schemas_;
  etw::KernelNetworkDecoder decoder_;
  CounterSink sink_;
  CounterEnded ended_;
  bool failed_ = false;  // Touched on the consumer thread only.
};

// The session, then its consumer: destroyed in reverse, the trace closed before the stop.
class SystemRun final : public CounterRun {
 public:
  SystemRun(etw::Session session, etw::Consumer consumer)
      : session_(std::move(session)), consumer_(std::move(consumer)) {}

  Result<std::uint64_t> Lost() override {
    const Result<native::EtwLosses> losses = session_.Losses();
    if (!losses) {
      return std::unexpected(losses.error());
    }
    return std::uint64_t{losses->events_lost} + losses->real_time_buffers_lost;
  }

 private:
  etw::Session session_;
  etw::Consumer consumer_;
};

class SystemCounterSource final : public CounterSource {
 public:
  explicit SystemCounterSource(workers::Workers& workers) : workers_(&workers) {}

  bool Elevated() override {
    const Result<native::Elevation> elevation = native::QueryElevation();
    return elevation && elevation->elevated;
  }

  Result<std::unique_ptr<CounterRun>> Start(CounterSink sink, CounterEnded ended) override {
    const Result<ProcessKey> owner = etw::ThisProcessKey();
    if (!owner) {
      return std::unexpected(owner.error());
    }
    const etw::SessionSpec spec = etw::KernelNetworkSession();
    Result<etw::Session> session = etw::Session::Start(spec, *owner);
    if (!session) {
      return std::unexpected(session.error());
    }
    Result<std::shared_ptr<etw::TraceSource>> source = etw::OpenRealTimeSource(
        session->name(), std::make_shared<DecodingSink>(std::move(sink), ended));
    if (!source) {
      return std::unexpected(source.error());
    }
    Result<etw::Consumer> consumer =
        etw::Consumer::Start(*workers_, spec.kind, *std::move(source), std::move(ended));
    if (!consumer) {
      return std::unexpected(consumer.error());
    }
    if (Result<void> enabled = session->EnableProviders(); !enabled) {
      return std::unexpected(enabled.error());
    }
    return std::make_unique<SystemRun>(*std::move(session), *std::move(consumer));
  }

  Result<void> StopByName() override {
    const Result<ProcessKey> owner = etw::ThisProcessKey();
    if (!owner) {
      return std::unexpected(owner.error());
    }
    return native::StopSessionByName(etw::SessionName(etw::KernelNetworkSession().kind, *owner));
  }

 private:
  workers::Workers* workers_;
};

}  // namespace

std::unique_ptr<CounterSource> MakeSystemCounterSource(workers::Workers& workers) {
  return std::make_unique<SystemCounterSource>(workers);
}

}  // namespace qi::services::detail
