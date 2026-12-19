#include "network_counting.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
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
#include "qi/services/network_counters_service.h"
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

  // The current attempt's state as last published, for a subscriber joining it.
  std::optional<CounterUpdate> Current() {
    const std::scoped_lock lock(mutex);
    if (!attempt || attempt->token != wanted.load()) {
      return std::nullopt;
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
  std::atomic<std::uint64_t> wanted{0};  // The token of the session in force; 0 once stopped.
  // Guards `attempt`. The start, the update and the stop hold it across their session calls, so
  // one session call runs at a time; the controller never takes it; StopAll waits kStopLockBound.
  std::timed_mutex mutex;
  std::optional<Attempt> attempt;
};

struct NetworkCounting::Session {
  Session(workers::Workers& pool, std::shared_ptr<State> worker_side)
      : workers(&pool), state(std::move(worker_side)) {}

  // The stop of the session: no attempt is wanted, and the I/O pool stops the one running.
  void End() {
    running = false;
    stop_posted = 0;
    state->wanted.store(0);
    static_cast<void>(workers->Submit(
        workers::Pool::kIo, L"network counters stop",
        [worker_side = state](const std::stop_token& /*stop*/) { worker_side->StopUnwanted(); }));
  }

  workers::Workers* workers;
  std::shared_ptr<State> state;
  bool running = false;           // From the start to the stop.
  std::uint64_t attempts = 0;     // Attempts started; the current one's token.
  std::uint64_t stops = 0;        // Stops posted.
  std::uint64_t stop_posted = 0;  // The posted stop in force; 0 when none is, or a Count came.
};

namespace {

// Offers `update` to each watch, unless a Stop of its subscriber came after `epochs` were read.
template <typename Watches, typename Epochs>
void OfferToEach(const Watches& watches, const Epochs& epochs, const CounterUpdate& update) {
  for (std::size_t i = 0; i < watches.size(); ++i) {
    watches.at(i).OfferFrom(epochs.at(i), update);
  }
}

[[nodiscard]] constexpr std::size_t IndexOf(CounterSubscriber subscriber) noexcept {
  return static_cast<std::size_t>(subscriber);
}

}  // namespace

NetworkCounting::NetworkCounting(workers::Workers& workers, workers::Dispatcher& dispatcher,
                                 LogSink& log, std::unique_ptr<CounterSource> source)
    : dispatcher_(&dispatcher),
      state_(std::make_shared<State>(log, std::move(source))),
      session_(std::make_shared<Session>(workers, state_)),
      watches_{Watch(dispatcher, L"network list counters"),
               Watch(dispatcher, L"process list counters")} {
  workers.AddShutdownStep(workers::Phase::kStopSessions, L"network counters",
                          [state = state_] { state->StopAll(); });
}

NetworkCounting::~NetworkCounting() {
  try {
    timer_.Cancel();
    for (const Watch& watch : watches_) {
      watch.Stop();
    }
    state_->wanted.store(0);
    state_->StopAll();
  } catch (...) {
    return;  // Out of memory in the log line or the stop by name: shutdown step 4 stops it.
  }
}

std::array<std::uint64_t, kCounterSubscriberCount> NetworkCounting::Epochs() const {
  std::array<std::uint64_t, kCounterSubscriberCount> epochs{};
  for (std::size_t i = 0; i < watches_.size(); ++i) {
    epochs.at(i) = watches_.at(i).Epoch();
  }
  return epochs;
}

void NetworkCounting::Count(CounterSubscriber subscriber, std::chrono::milliseconds interval,
                            std::uint64_t generation, Updates<CounterUpdate> updates) {
  const std::size_t index = IndexOf(subscriber);
  const bool joins = !counting_.at(index);
  timer_.Cancel();
  watches_.at(index).Watch(generation, std::move(updates));
  counting_.at(index) = true;
  session_->stop_posted = 0;  // A posted stop finds the session wanted again.
  // A task offers nothing to a subscriber once a Stop of it comes after this Count, so its later
  // show never receives what an earlier one asked for.
  const std::array<std::uint64_t, kCounterSubscriberCount> epochs = Epochs();
  workers::Workers& workers = *session_->workers;
  if (!session_->running) {
    session_->running = true;
    const std::uint64_t token = ++session_->attempts;
    state_->wanted.store(token);
    static_cast<void>(workers.Submit(
        workers::Pool::kIo, L"network counters start",
        [state = state_, watches = watches_, token, epochs](const std::stop_token& /*stop*/) {
          if (std::optional<CounterUpdate> update = state->Start(token)) {
            OfferToEach(watches, epochs, *update);
          }
        }));
  } else if (joins) {
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"network counters join",
                                     [state = state_, watch = watches_.at(index),
                                      epoch = epochs.at(index)](const std::stop_token& /*stop*/) {
                                       if (std::optional<CounterUpdate> update = state->Current()) {
                                         watch.OfferFrom(epoch, *std::move(update));
                                       }
                                     }));
  }
  timer_ =
      workers.Every(interval, workers::Pool::kIo, L"network counters",
                    [state = state_, watches = watches_, epochs](const std::stop_token& /*stop*/) {
                      if (std::optional<CounterUpdate> update = state->Tick()) {
                        OfferToEach(watches, epochs, *update);
                      }
                    });
}

void NetworkCounting::Stop(CounterSubscriber subscriber) {
  const std::size_t index = IndexOf(subscriber);
  watches_.at(index).Stop();
  if (!counting_.at(index)) {
    return;
  }
  counting_.at(index) = false;
  if (std::ranges::any_of(counting_, std::identity{})) {
    return;
  }
  timer_.Cancel();
  timer_ = workers::TimerHandle();
  const std::uint64_t stop = ++session_->stops;
  session_->stop_posted = stop;
  try {
    dispatcher_->Post(L"network counters last stop",
                      [session = std::weak_ptr<Session>(session_), stop] {
                        const std::shared_ptr<Session> current = session.lock();
                        if (current && current->stop_posted == stop) {
                          current->End();
                        }
                      });
  } catch (...) {
    session_->End();  // Out of memory posting: the session stops now.
  }
}

}  // namespace qi::services::detail
