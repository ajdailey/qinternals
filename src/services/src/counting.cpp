#include "counting.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

#include "counter_source.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/session_lock.h"
#include "qi/native/performance_clock.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

constexpr std::wstring_view kComponent = L"services";
constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.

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

template <typename Kind>
struct Counting<Kind>::State {
  using Counters = typename Kind::Counters;

  // One Count's session, or its reason for having none.
  struct Attempt {
    std::uint64_t token = 0;
    CounterStatus status = CounterStatus::kOff;
    std::chrono::system_clock::time_point since{};
    std::optional<Error> error;
    std::uint64_t lost = 0;
    bool undecoded_logged = false;
    std::shared_ptr<Counters> counters;
    std::shared_ptr<FailureSlot> failure;
    std::shared_ptr<const typename Kind::Table> table;
    std::unique_ptr<CounterRun> run;  // Last: destroyed before what its consumer uses.

    [[nodiscard]] Update Now() const {
      return {.status = status,
              .since = since,
              .table = status == CounterStatus::kCounting ? table : nullptr,
              .events_lost = lost,
              .error = error};
    }
  };

  State(LogSink& sink, std::unique_ptr<CounterSource<Event>> counter_source)
      : log(&sink),
        source(std::move(counter_source)),
        session_lock(sink, std::wstring(kComponent), std::wstring(Kind::kName),
                     {.locked = [this] { attempt.reset(); },
                      .by_name = [this] { return source->StopByName(); }}) {}

  // The attempt of `token`, unless a Stop or a later Count came first.
  std::optional<Update> Start(std::uint64_t token) {
    const std::unique_lock lock = session_lock.Lock();
    if (wanted.load() != token || (attempt && attempt->token == token)) {
      return std::nullopt;
    }
    attempt.reset();
    Attempt started;
    started.token = token;
    if (!source->Elevated()) {
      started.status = CounterStatus::kAdministrator;
    } else {
      started.counters = std::make_shared<Counters>(source->Clock());
      started.failure = std::make_shared<FailureSlot>();
      Result<std::unique_ptr<CounterRun>> run = StartRun(started);
      if (wanted.load() != token) {
        return std::nullopt;  // A Stop came during the start: the run stops here, unwanted.
      }
      if (run) {
        started.run = *std::move(run);
        started.status = CounterStatus::kCounting;
        started.since = std::chrono::system_clock::now();
        const native::PerformanceClock now = source->Clock();
        started.counters->StartRates(now.counter);
        started.table = started.counters->Publish(now);
      } else {
        Fail(started, run.error());
      }
    }
    attempt = std::move(started);
    return attempt->Now();
  }

  // The current attempt's state: a failed session stopped, the counts published.
  std::optional<Update> Tick() {
    const std::unique_lock lock = session_lock.Lock();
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
        attempt->table = attempt->counters->Publish(source->Clock());
        SetUndecoded(*attempt, attempt->run->Undecoded());
      }
    }
    return attempt->Now();
  }

  // Unavailable while no event could be decoded, counting again once one is.
  void SetUndecoded(Attempt& running, std::optional<Error> error) const {
    if (error && !running.undecoded_logged) {
      running.undecoded_logged = true;
      LogUnavailable(*error);
    }
    running.status = error ? CounterStatus::kUnavailable : CounterStatus::kCounting;
    running.error = std::move(error);
  }

  // The current attempt's state as last published, for a subscriber joining it.
  std::optional<Update> Current() {
    const std::unique_lock lock = session_lock.Lock();
    if (!attempt || attempt->token != wanted.load()) {
      return std::nullopt;
    }
    return attempt->Now();
  }

  // Stops a session no Count wants any more.
  void StopUnwanted() {
    const std::unique_lock lock = session_lock.Lock();
    if (attempt && attempt->token != wanted.load()) {
      attempt.reset();
    }
  }

  [[nodiscard]] Result<std::unique_ptr<CounterRun>> StartRun(const Attempt& started) const {
    try {
      return source->Start(
          [counters = started.counters](const Event& event, std::int64_t timestamp) {
            counters->Add(event, timestamp);
          },
          [failure = started.failure](const Error& error) { failure->Set(error); });
    } catch (const std::exception&) {
      return std::unexpected(Error::Win32(
          kErrorOutOfMemory, std::wstring(Kind::kName) + L": " + CurrentExceptionText()));
    }
  }

  void Fail(Attempt& failed, const Error& error) const {
    failed.status = CounterStatus::kUnavailable;
    failed.error = error;
    failed.table.reset();
    LogUnavailable(error);
  }

  void LogUnavailable(const Error& error) const {
    log->Write(LogLevel::kWarn, kComponent,
               std::wstring(Kind::kName) + L" unavailable: " + error.ToString());
  }

  LogSink* log;
  std::unique_ptr<CounterSource<Event>> source;
  std::atomic<std::uint64_t> wanted{0};  // The token of the session in force; 0 once stopped.
  std::optional<Attempt> attempt;        // Under session_lock; the controller never takes it.
  // Held across the start, the update and the stop: one session call runs at a time.
  etw::SessionLock session_lock;
};

template <typename Kind>
struct Counting<Kind>::Session {
  Session(workers::Workers& pool, std::shared_ptr<State> worker_side)
      : workers(&pool), state(std::move(worker_side)) {}

  // The stop of the session: no attempt is wanted, and the I/O pool stops the one running.
  void End() {
    running = false;
    stop_posted = 0;
    state->wanted.store(0);
    static_cast<void>(workers->Submit(
        workers::Pool::kIo, std::format(L"{} stop", Kind::kName),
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
template <typename Watches, typename Epochs, typename Update>
void OfferToEach(const Watches& watches, const Epochs& epochs, const Update& update) {
  for (std::size_t i = 0; i < watches.size(); ++i) {
    watches.at(i).OfferFrom(epochs.at(i), update);
  }
}

[[nodiscard]] constexpr std::size_t IndexOf(CounterSubscriber subscriber) noexcept {
  return static_cast<std::size_t>(subscriber);
}

}  // namespace

template <typename Kind>
Counting<Kind>::Counting(workers::Workers& workers, workers::Dispatcher& dispatcher, LogSink& log,
                         std::unique_ptr<CounterSource<Event>> source)
    : dispatcher_(&dispatcher),
      state_(std::make_shared<State>(log, std::move(source))),
      session_(std::make_shared<Session>(workers, state_)),
      watches_{Watch(dispatcher, Kind::kUpdateTasks.front()),
               Watch(dispatcher, Kind::kUpdateTasks.back())} {
  state_->session_lock.StopAtShutdown(workers, std::wstring(Kind::kName), state_);
}

template <typename Kind>
Counting<Kind>::~Counting() {
  try {
    timer_.Cancel();
    for (const Watch& watch : watches_) {
      watch.Stop();
    }
    state_->wanted.store(0);
    state_->session_lock.StopAll();
  } catch (...) {
    return;  // Out of memory in the log line or the stop by name: shutdown step 4 stops it.
  }
}

template <typename Kind>
std::array<std::uint64_t, kCounterSubscriberCount> Counting<Kind>::Epochs() const {
  std::array<std::uint64_t, kCounterSubscriberCount> epochs{};
  for (std::size_t i = 0; i < watches_.size(); ++i) {
    epochs.at(i) = watches_.at(i).Epoch();
  }
  return epochs;
}

template <typename Kind>
void Counting<Kind>::Count(CounterSubscriber subscriber, std::chrono::milliseconds interval,
                           std::uint64_t generation, Updates<Update> updates) {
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
        workers::Pool::kIo, std::format(L"{} start", Kind::kName),
        [state = state_, watches = watches_, token, epochs](const std::stop_token& /*stop*/) {
          if (std::optional<Update> update = state->Start(token)) {
            OfferToEach(watches, epochs, *update);
          }
        }));
  } else if (joins) {
    static_cast<void>(workers.Submit(workers::Pool::kIo, std::format(L"{} join", Kind::kName),
                                     [state = state_, watch = watches_.at(index),
                                      epoch = epochs.at(index)](const std::stop_token& /*stop*/) {
                                       if (std::optional<Update> update = state->Current()) {
                                         watch.OfferFrom(epoch, *std::move(update));
                                       }
                                     }));
  }
  timer_ =
      workers.Every(interval, workers::Pool::kIo, std::format(L"{} update", Kind::kName),
                    [state = state_, watches = watches_, epochs](const std::stop_token& /*stop*/) {
                      if (std::optional<Update> update = state->Tick()) {
                        OfferToEach(watches, epochs, *update);
                      }
                    });
}

template <typename Kind>
void Counting<Kind>::Stop(CounterSubscriber subscriber) {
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
    dispatcher_->Post(Kind::kLastStopTask, [session = std::weak_ptr<Session>(session_), stop] {
      const std::shared_ptr<Session> current = session.lock();
      if (current && current->stop_posted == stop) {
        current->End();
      }
    });
  } catch (...) {
    session_->End();  // Out of memory posting: the session stops now.
  }
}

template class Counting<NetworkSessionKind>;
template class Counting<DiskSessionKind>;

}  // namespace qi::services::detail
