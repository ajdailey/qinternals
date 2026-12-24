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
#include "qi/etw/consumer.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"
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
        sink_(**decoded, event.timestamp);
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
  SystemRun(std::unique_ptr<etw::TraceSession> session, etw::Consumer consumer)
      : session_(std::move(session)), consumer_(std::move(consumer)) {}

  Result<std::uint64_t> Lost() override {
    const Result<native::EtwLosses> losses = session_->Losses();
    if (!losses) {
      return std::unexpected(losses.error());
    }
    return std::uint64_t{losses->events_lost} + losses->real_time_buffers_lost;
  }

 private:
  std::unique_ptr<etw::TraceSession> session_;
  etw::Consumer consumer_;
};

// The Kernel-Network session through etw::MakeSystemSessionBackend.
class SystemCounterSource final : public CounterSource {
 public:
  explicit SystemCounterSource(workers::Workers& workers)
      : workers_(&workers), backend_(etw::MakeSystemSessionBackend()) {}

  bool Elevated() override { return backend_->Elevated(); }
  native::PerformanceClock Clock() override { return native::QueryPerformanceClock(); }

  Result<std::unique_ptr<CounterRun>> Start(CounterSink sink, CounterEnded ended) override {
    const etw::SessionSpec spec = etw::KernelNetworkSession();
    Result<std::unique_ptr<etw::TraceSession>> session = backend_->Start(spec);
    if (!session) {
      return std::unexpected(session.error());
    }
    Result<std::shared_ptr<etw::TraceSource>> source =
        (*session)->Open(std::make_shared<DecodingSink>(std::move(sink), ended));
    if (!source) {
      return std::unexpected(source.error());
    }
    Result<etw::Consumer> consumer =
        etw::Consumer::Start(*workers_, spec.kind, *std::move(source), std::move(ended));
    if (!consumer) {
      return std::unexpected(consumer.error());
    }
    if (const auto enabled = (*session)->EnableProviders(); !enabled) {
      return std::unexpected(enabled.error());
    }
    return std::make_unique<SystemRun>(*std::move(session), *std::move(consumer));
  }

  Result<void> StopByName() override { return backend_->StopByName(etw::KernelNetworkSession()); }

 private:
  workers::Workers* workers_;
  std::unique_ptr<etw::SessionBackend> backend_;
};

}  // namespace

std::unique_ptr<CounterSource> MakeSystemCounterSource(workers::Workers& workers) {
  return std::make_unique<SystemCounterSource>(workers);
}

}  // namespace qi::services::detail
