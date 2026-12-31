#include <atomic>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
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

// What a session's events gave, for its run on another thread.
struct DecodeResults {
  std::atomic<std::uint64_t> failed{0};
  std::atomic<bool> any_decoded{false};
  std::mutex mutex;
  std::optional<Error> first_failure;  // Under `mutex`.
};

// Decodes each event of a session on the consumer thread. One that cannot be decoded is counted and
// the counting goes on: a program can write a malformed one. An exception ends it: `ended` runs
// once and later events are dropped.
template <typename Event>
class DecodingSink final : public native::EtwEventSink {
 public:
  DecodingSink(Decode<Event> decode, CounterSink<Event> sink, CounterEnded ended,
               std::shared_ptr<DecodeResults> results)
      : decode_(std::move(decode)),
        sink_(std::move(sink)),
        ended_(std::move(ended)),
        results_(std::move(results)) {}

  void OnEvent(const native::EtwEvent& event) noexcept override {
    if (failed_) {
      return;
    }
    try {
      const Result<std::optional<Event>> decoded = decode_(event);
      if (!decoded) {
        if (results_->failed.fetch_add(1) == 0) {
          const std::scoped_lock lock(results_->mutex);
          results_->first_failure = decoded.error();
        }
      } else if (*decoded) {
        sink_(**decoded, event.timestamp);
        results_->any_decoded.store(true);
      }
    } catch (const std::exception&) {
      failed_ = true;
      End();
    }
  }

 private:
  // Reports the exception in flight.
  void End() noexcept {
    try {
      ended_(Error::Win32(kErrorOutOfMemory, L"counters event: " + CurrentExceptionText()));
    } catch (const std::exception&) {
      results_->failed.fetch_add(1);  // No memory for the report either: the loss shows.
    }
  }

  Decode<Event> decode_;
  CounterSink<Event> sink_;
  CounterEnded ended_;
  std::shared_ptr<DecodeResults> results_;
  bool failed_ = false;  // Touched on the consumer thread only.
};

// The session, then its consumer: destroyed in reverse, the trace closed before the stop.
class SystemRun final : public CounterRun {
 public:
  SystemRun(std::unique_ptr<etw::TraceSession> session, etw::Consumer consumer,
            std::shared_ptr<DecodeResults> results)
      : session_(std::move(session)),
        consumer_(std::move(consumer)),
        results_(std::move(results)) {}

  Result<std::uint64_t> Lost() override {
    const Result<native::EtwLosses> losses = session_->Losses();
    if (!losses) {
      return std::unexpected(losses.error());
    }
    return std::uint64_t{losses->events_lost} + losses->real_time_buffers_lost +
           results_->failed.load();
  }
  std::optional<Error> Undecoded() override {
    if (results_->any_decoded.load()) {
      return std::nullopt;
    }
    const std::scoped_lock lock(results_->mutex);
    return results_->first_failure;
  }

 private:
  std::unique_ptr<etw::TraceSession> session_;
  etw::Consumer consumer_;
  std::shared_ptr<DecodeResults> results_;
};

// The session of `spec` through `backend`.
template <typename Event>
class SystemCounterSource final : public CounterSource<Event> {
 public:
  // `make_decode` gives each session's Decode.
  SystemCounterSource(workers::Workers& workers, std::unique_ptr<etw::SessionBackend> backend,
                      etw::SessionSpec spec, std::function<Decode<Event>()> make_decode)
      : workers_(&workers),
        backend_(std::move(backend)),
        spec_(std::move(spec)),
        make_decode_(std::move(make_decode)) {}

  bool Elevated() override { return backend_->Elevated(); }
  native::PerformanceClock Clock() override { return native::QueryPerformanceClock(); }

  Result<std::unique_ptr<CounterRun>> Start(CounterSink<Event> sink, CounterEnded ended) override {
    Result<std::unique_ptr<etw::TraceSession>> session = backend_->Start(spec_);
    if (!session) {
      return std::unexpected(session.error());
    }
    auto results = std::make_shared<DecodeResults>();
    Result<std::shared_ptr<etw::TraceSource>> source = (*session)->Open(
        std::make_shared<DecodingSink<Event>>(make_decode_(), std::move(sink), ended, results));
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
    return std::make_unique<SystemRun>(*std::move(session), *std::move(consumer),
                                       std::move(results));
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
      workers, etw::MakeSystemSessionBackend(), etw::KernelNetworkSession(), [] {
        return [decoding = std::make_shared<NetworkDecoding>()](const native::EtwEvent& event) {
          return decoding->decoder.Decode(event);
        };
      });
}

std::unique_ptr<CounterSource<etw::DiskEvent>> MakeDiskCounterSource(
    workers::Workers& workers, std::unique_ptr<etw::SessionBackend> backend) {
  return std::make_unique<SystemCounterSource<etw::DiskEvent>>(
      workers, std::move(backend), etw::KernelDiskSession(), [] { return etw::DecodeKernelDisk; });
}

}  // namespace qi::services::detail
