#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "counter_source.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/kernel_disk.h"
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

// Decodes one event of a session on its consumer thread; nullopt for one that counts nothing.
template <typename Event>
using Decode = std::function<Result<std::optional<Event>>(const native::EtwEvent& event)>;

// Decodes each event of a session on the consumer thread. The first decode failure ends the
// counting: `ended` runs once and later events are dropped.
template <typename Event>
class DecodingSink final : public native::EtwEventSink {
 public:
  DecodingSink(Decode<Event> decode, CounterSink<Event> sink, CounterEnded ended)
      : decode_(std::move(decode)), sink_(std::move(sink)), ended_(std::move(ended)) {}

  void OnEvent(const native::EtwEvent& event) noexcept override {
    if (failed_) {
      return;
    }
    try {
      const Result<std::optional<Event>> decoded = decode_(event);
      if (!decoded) {
        failed_ = true;
        ended_(decoded.error());
      } else if (*decoded) {
        sink_(**decoded, event.timestamp);
      }
    } catch (const std::exception&) {
      failed_ = true;
      ended_(Error::Win32(kErrorOutOfMemory, L"counters event: " + CurrentExceptionText()));
    }
  }

 private:
  Decode<Event> decode_;
  CounterSink<Event> sink_;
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

// The session of `spec` through etw::MakeSystemSessionBackend.
template <typename Event>
class SystemCounterSource final : public CounterSource<Event> {
 public:
  // `make_decode` gives each session's Decode.
  SystemCounterSource(workers::Workers& workers, etw::SessionSpec spec,
                      std::function<Decode<Event>()> make_decode)
      : workers_(&workers),
        backend_(etw::MakeSystemSessionBackend()),
        spec_(std::move(spec)),
        make_decode_(std::move(make_decode)) {}

  bool Elevated() override { return backend_->Elevated(); }
  native::PerformanceClock Clock() override { return native::QueryPerformanceClock(); }

  Result<std::unique_ptr<CounterRun>> Start(CounterSink<Event> sink, CounterEnded ended) override {
    Result<std::unique_ptr<etw::TraceSession>> session = backend_->Start(spec_);
    if (!session) {
      return std::unexpected(session.error());
    }
    Result<std::shared_ptr<etw::TraceSource>> source = (*session)->Open(
        std::make_shared<DecodingSink<Event>>(make_decode_(), std::move(sink), ended));
    if (!source) {
      return std::unexpected(source.error());
    }
    Result<etw::Consumer> consumer =
        etw::Consumer::Start(*workers_, spec_.kind, *std::move(source), std::move(ended));
    if (!consumer) {
      return std::unexpected(consumer.error());
    }
    if (const auto enabled = (*session)->EnableProviders(); !enabled) {
      return std::unexpected(enabled.error());
    }
    return std::make_unique<SystemRun>(*std::move(session), *std::move(consumer));
  }

  Result<void> StopByName() override { return backend_->StopByName(spec_); }

 private:
  workers::Workers* workers_;
  std::unique_ptr<etw::SessionBackend> backend_;
  etw::SessionSpec spec_;
  std::function<Decode<Event>()> make_decode_;
};

// A Kernel-Network decoder over its session's schemas.
struct NetworkDecoding {
  etw::SchemaCache schemas{native::QueryEventLayout};
  etw::KernelNetworkDecoder decoder{schemas};
};

}  // namespace

std::unique_ptr<CounterSource<etw::NetworkEvent>> MakeNetworkCounterSource(
    workers::Workers& workers) {
  return std::make_unique<SystemCounterSource<etw::NetworkEvent>>(
      workers, etw::KernelNetworkSession(), [] {
        return [decoding = std::make_shared<NetworkDecoding>()](const native::EtwEvent& event) {
          return decoding->decoder.Decode(event);
        };
      });
}

std::unique_ptr<CounterSource<etw::DiskEvent>> MakeDiskCounterSource(workers::Workers& workers,
                                                                     LogSink& log) {
  // One decoder for every session, so an unknown layout logs one WARN, not one per show.
  return std::make_unique<SystemCounterSource<etw::DiskEvent>>(
      workers, etw::KernelDiskSession(), [decoder = std::make_shared<etw::KernelDiskDecoder>(log)] {
        return [decoder](const native::EtwEvent& event) -> Result<std::optional<etw::DiskEvent>> {
          return decoder->Decode(event);
        };
      });
}

}  // namespace qi::services::detail
