// The GUI tests' counters services: the real one of each kind over a scripted CounterSource,
// counting each subscriber's Count calls and the session's starts. The source starts no ETW
// session, so the GUI lane needs no elevation; a test sets whether it reads as elevated
// (unelevated, the lists show "(administrator)") and the lost-event count each update carries. Each
// session delivers one event, of the process with PID kCountedPid, which only a test that reads it
// lists.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include "counter_source.h"
#include "counting.h"
#include "event_rates.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/kernel_disk.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/performance_clock.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/operation.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::ui::test {

inline constexpr std::uint32_t kCountedPid = 990'000;
inline constexpr std::uint32_t kDiskBytes = 5 * 1'048'576;  // Read in the event's second: 5 MB/s.
inline constexpr std::uint32_t kNetworkBytes = 1'250'000;   // Sent likewise: 10 Mbps.

// 192.0.2.1, since loopback traffic does not count for the process.
inline constexpr decltype(etw::NetworkEvent::remote_address) kMockRemote{192, 0, 2, 1};

// The event a session of each kind delivers.
[[nodiscard]] constexpr etw::DiskEvent ScriptedEvent(std::type_identity<etw::DiskEvent> /*kind*/) {
  return {.direction = etw::DiskDirection::kRead, .pid = kCountedPid, .size = kDiskBytes};
}
[[nodiscard]] constexpr etw::NetworkEvent ScriptedEvent(
    std::type_identity<etw::NetworkEvent> /*kind*/) {
  etw::NetworkEvent event;
  event.direction = etw::NetworkDirection::kSend;
  event.pid = kCountedPid;
  event.size = kNetworkBytes;
  event.remote_address = kMockRemote;
  return event;
}

// The scripted clock: it stands still but for each session's first update, so a rate, once shown,
// stays.
inline constexpr std::int64_t kScriptFrequency = 10'000'000;
inline constexpr std::int64_t kScriptStart = 500 * kScriptFrequency;
inline constexpr std::uint64_t kScriptSystemTime = 134'000'000'000'000'000;  // FILETIME, in 2025.

// What the scripted source reads and records; shared with its runs, which workers start.
struct CounterScript {
  std::atomic<bool> elevated{true};
  std::atomic<std::uint64_t> lost{0};
  std::atomic<int> starts{0};
  std::atomic<int> runs{0};  // Runs alive: a session that runs.
  std::atomic<std::int64_t> clock{kScriptStart};
};

template <typename Event>
class ScriptedRun final : public services::detail::CounterRun {
 public:
  ScriptedRun(std::shared_ptr<CounterScript> script, services::detail::CounterSink<Event> sink)
      : script_(std::move(script)), sink_(std::move(sink)) {
    script_->runs.fetch_add(1);
  }
  ScriptedRun(const ScriptedRun&) = delete;
  ScriptedRun& operator=(const ScriptedRun&) = delete;
  ScriptedRun(ScriptedRun&&) = delete;
  ScriptedRun& operator=(ScriptedRun&&) = delete;
  ~ScriptedRun() override { script_->runs.fetch_sub(1); }

  // Every update calls it before it publishes. The first delivers the event, half a second after
  // the session's start, and moves the clock on until the start's first second is a rate.
  [[nodiscard]] Result<std::uint64_t> Lost() override {
    if (!delivered_) {
      delivered_ = true;
      sink_(ScriptedEvent(std::type_identity<Event>()),
            script_->clock.load() + (kScriptFrequency / 2));
      constexpr std::chrono::milliseconds kSecond{1000};
      script_->clock.fetch_add((services::detail::kLateEventWait + kSecond).count() *
                               (kScriptFrequency / kSecond.count()));
    }
    return script_->lost.load();
  }
  [[nodiscard]] std::optional<Error> Undecoded() override { return std::nullopt; }

 private:
  std::shared_ptr<CounterScript> script_;
  services::detail::CounterSink<Event> sink_;
  bool delivered_ = false;
};

template <typename Event>
class ScriptedSource final : public services::detail::CounterSource<Event> {
 public:
  explicit ScriptedSource(std::shared_ptr<CounterScript> script) : script_(std::move(script)) {}

  [[nodiscard]] bool Elevated() override { return script_->elevated.load(); }
  [[nodiscard]] native::PerformanceClock Clock() override {
    const std::int64_t counter = script_->clock.load();
    return {.frequency = kScriptFrequency,  // FILETIME's.
            .counter = counter,
            .system_time = kScriptSystemTime + static_cast<std::uint64_t>(counter - kScriptStart)};
  }
  [[nodiscard]] Result<std::unique_ptr<services::detail::CounterRun>> Start(
      services::detail::CounterSink<Event> sink,
      services::detail::CounterEnded /*ended*/) override {
    script_->starts.fetch_add(1);
    return std::make_unique<ScriptedRun<Event>>(script_, std::move(sink));
  }
  [[nodiscard]] Result<void> StopByName() override { return {}; }

 private:
  std::shared_ptr<CounterScript> script_;
};

template <typename Kind>
class ScriptedCounters final : public services::CountersService<typename Kind::Table> {
 public:
  using Update = services::CounterUpdateOf<typename Kind::Table>;
  using Subscriber = services::CounterSubscriber;

  // Each reference outlives this object; `elevated` is the source's start.
  ScriptedCounters(workers::Workers& workers, workers::Dispatcher& dispatcher, LogSink& log,
                   bool elevated)
      : real_(workers, dispatcher, log,
              std::make_unique<ScriptedSource<typename Kind::Event>>(script_)) {
    script_->elevated.store(elevated);
  }

  void Count(Subscriber subscriber, std::chrono::milliseconds interval, std::uint64_t generation,
             services::Updates<Update> updates) override {
    ++counts_.at(Index(subscriber));
    counting_.at(Index(subscriber)) = true;
    real_.Count(subscriber, interval, generation, std::move(updates));
  }
  void Stop(Subscriber subscriber) override {
    counting_.at(Index(subscriber)) = false;
    real_.Stop(subscriber);
  }

  // The lost-event count of every update from here on.
  void set_lost(std::uint64_t lost) { script_->lost.store(lost); }
  // Count calls of `subscriber` so far.
  [[nodiscard]] int counts(Subscriber subscriber) const { return counts_.at(Index(subscriber)); }
  // Whether `subscriber` counts: between a Count and a Stop.
  [[nodiscard]] bool counting(Subscriber subscriber) const {
    return counting_.at(Index(subscriber));
  }
  // Sessions started so far, and whether one runs.
  [[nodiscard]] int starts() const { return script_->starts.load(); }
  [[nodiscard]] bool running() const { return script_->runs.load() > 0; }

 private:
  [[nodiscard]] static std::size_t Index(Subscriber subscriber) {
    return static_cast<std::size_t>(subscriber);
  }

  std::shared_ptr<CounterScript> script_ = std::make_shared<CounterScript>();
  services::detail::Counting<Kind> real_;
  std::array<int, services::kCounterSubscriberCount> counts_{};
  std::array<bool, services::kCounterSubscriberCount> counting_{};
};

using CountingCounters = ScriptedCounters<services::detail::NetworkSessionKind>;
using CountingDiskCounters = ScriptedCounters<services::detail::DiskSessionKind>;

}  // namespace qi::ui::test
