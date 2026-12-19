#include "network_counting.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

#include "network_counters.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/kernel_network.h"
#include "qi/services/network_counters.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

constexpr std::wstring_view kComponent = L"services";
constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.
// How long shutdown step 4 waits for a session call to return before it stops the session by name.
constexpr std::chrono::seconds kStopLockBound{1};

// The first failure of one attempt's session, set on the consumer thread.
class FailureSlot {
 public:
  void Set(const Error& error) noexcept {
    try {
      const std::scoped_lock lock(mutex_);
      if (!failure_) {
        failure_ = error;
      }
    } catch (...) {
      return;  // Out of memory copying the text: the session is not marked failed.
    }
  }
  [[nodiscard]] std::optional<Error> Take() {
    const std::scoped_lock lock(mutex_);
    return failure_;
  }

 private:
  std::mutex mutex_;  // Guards failure_; held for no call.
  std::optional<Error> failure_;
};

}  // namespace

struct NetworkCounting::State {
  // One Count's session, or its reason for having none.
  struct Attempt {
    std::uint64_t token = 0;
    CounterStatus status = CounterStatus::kOff;
    std::chrono::system_clock::time_point since{};
    std::optional<Error> error;
    std::uint64_t lost = 0;
    std::shared_ptr<NetworkCounters> counters;
    std::shared_ptr<FailureSlot> failure;
    std::shared_ptr<const NetworkCounterTable> table;
    std::unique_ptr<CounterRun> run;  // Last: destroyed before what its consumer uses.

    [[nodiscard]] CounterUpdate Update() const {
      return {.status = status,
              .since = since,
              .table = status == CounterStatus::kCounting ? table : nullptr,
              .events_lost = lost,
              .error = error};
    }
  };

  State(LogSink& sink, std::unique_ptr<CounterSource> counter_source)
      : log(&sink), source(std::move(counter_source)) {}

  // The attempt of `token`, unless a Stop or a later Count came first.
  std::optional<CounterUpdate> Start(std::uint64_t token) {
    const std::scoped_lock lock(mutex);
    if (wanted.load() != token || (attempt && attempt->token == token)) {
      return std::nullopt;
    }
    attempt.reset();
    Attempt started;
    started.token = token;
    if (!source->Elevated()) {
      started.status = CounterStatus::kAdministrator;
    } else {
      started.counters = std::make_shared<NetworkCounters>(std::chrono::steady_clock::now());
      started.failure = std::make_shared<FailureSlot>();
      Result<std::unique_ptr<CounterRun>> run = StartRun(started);
      if (wanted.load() != token) {
        return std::nullopt;  // A Stop came during the start: the run stops here, unwanted.
      }
      if (run) {
        started.run = *std::move(run);
        started.status = CounterStatus::kCounting;
        started.since = std::chrono::system_clock::now();
        started.table = started.counters->Publish(std::chrono::steady_clock::now());
      } else {
        Fail(started, run.error());
      }
    }
    attempt = std::move(started);
    return attempt->Update();
  }

  // The current attempt's state: a failed session stopped, the counts published.
  std::optional<CounterUpdate> Tick() {
    const std::scoped_lock lock(mutex);
    if (!attempt || attempt->token != wanted.load()) {
      return std::nullopt;
    }
    if (attempt->run) {
      if (std::optional<Error> failure = attempt->failure->Take()) {
        attempt->run.reset();
        Fail(*attempt, *failure);
      } else {
        if (const Result<std::uint64_t> lost = attempt->run->Lost()) {
          attempt->lost = *lost;
        }
        attempt->table = attempt->counters->Publish(std::chrono::steady_clock::now());
      }
    }
    return attempt->Update();
  }

  // Stops a session no Count wants any more.
  void StopUnwanted() {
    const std::scoped_lock lock(mutex);
    if (attempt && attempt->token != wanted.load()) {
      attempt.reset();
    }
  }

  // Shutdown step 4 and the destructor. A worker still inside a session call past
  // kStopLockBound keeps the lock: the session is then stopped by its name instead.
  void StopAll() {
    std::unique_lock lock(mutex, std::defer_lock);
    if (!lock.try_lock_for(kStopLockBound)) {
      const Result<void> stopped = source->StopByName();
      log->Write(LogLevel::kWarn, kComponent,
                 L"network counters: a session call has not returned; stop by name: " +
                     (stopped ? std::wstring(L"done") : stopped.error().ToString()));
      return;
    }
    attempt.reset();
  }

  [[nodiscard]] Result<std::unique_ptr<CounterRun>> StartRun(const Attempt& started) const {
    try {
      return source->Start(
          [counters = started.counters](const etw::NetworkEvent& event) { counters->Add(event); },
          [failure = started.failure](const Error& error) { failure->Set(error); });
    } catch (const std::exception&) {
      return std::unexpected(
          Error::Win32(kErrorOutOfMemory, L"network counters: " + CurrentExceptionText()));
    }
  }

  void Fail(Attempt& failed, const Error& error) const {
    failed.status = CounterStatus::kUnavailable;
    failed.error = error;
    failed.table.reset();
    log->Write(LogLevel::kWarn, kComponent, L"network counters unavailable: " + error.ToString());
  }

  LogSink* log;
  std::unique_ptr<CounterSource> source;
  std::atomic<std::uint64_t> wanted{0};  // The token of the Count in force; 0 after Stop.
  // Guards `attempt`. The start, the update and the stop hold it across their session calls, so
  // one session call runs at a time; the controller never takes it; StopAll waits kStopLockBound.
  std::timed_mutex mutex;
  std::optional<Attempt> attempt;
};

NetworkCounting::NetworkCounting(workers::Workers& workers, workers::Dispatcher& dispatcher,
                                 LogSink& log, std::unique_ptr<CounterSource> source)
    : workers_(&workers),
      state_(std::make_shared<State>(log, std::move(source))),
      watch_(dispatcher, L"network counters") {
  workers.AddShutdownStep(workers::Phase::kStopSessions, L"network counters",
                          [state = state_] { state->StopAll(); });
}

NetworkCounting::~NetworkCounting() {
  try {
    timer_.Cancel();
    watch_.Stop();
    state_->wanted.store(0);
    state_->StopAll();
  } catch (...) {
    return;  // Out of memory in the log line or the stop by name: shutdown step 4 stops it.
  }
}

void NetworkCounting::Count(std::chrono::milliseconds interval, std::uint64_t generation,
                            Updates<CounterUpdate> updates) {
  timer_.Cancel();
  watch_.Watch(generation, std::move(updates));
  // A task offers nothing once a Stop comes after this Count, so a later show never receives it.
  const std::uint64_t epoch = watch_.Epoch();
  if (!counting_) {
    counting_ = true;
    const std::uint64_t token = ++attempts_;
    state_->wanted.store(token);
    static_cast<void>(workers_->Submit(
        workers::Pool::kIo, L"network counters start",
        [state = state_, watch = watch_, token, epoch](const std::stop_token& /*stop*/) {
          if (std::optional<CounterUpdate> update = state->Start(token)) {
            watch.OfferFrom(epoch, *std::move(update));
          }
        }));
  }
  timer_ =
      workers_->Every(interval, workers::Pool::kIo, L"network counters",
                      [state = state_, watch = watch_, epoch](const std::stop_token& /*stop*/) {
                        if (std::optional<CounterUpdate> update = state->Tick()) {
                          watch.OfferFrom(epoch, *std::move(update));
                        }
                      });
}

void NetworkCounting::Stop() {
  timer_.Cancel();
  timer_ = workers::TimerHandle();
  watch_.Stop();
  if (!counting_) {
    return;
  }
  counting_ = false;
  state_->wanted.store(0);
  static_cast<void>(workers_->Submit(
      workers::Pool::kIo, L"network counters stop",
      [state = state_](const std::stop_token& /*stop*/) { state->StopUnwanted(); }));
}

}  // namespace qi::services::detail
