// A SessionBackend whose one session delivers the test's events, for the rundown sessions' tests.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"

namespace qi::etw::test {

// When the fake consumer fails.
enum class Fails : std::uint8_t { kBeforeEvents, kAfterEvents };

// A source that delivers `events` to its sink, then returns once its session stops, with
// `fails_with` when set; or fails with it before any event.
class FakeRundownSource final : public TraceSource {
 public:
  FakeRundownSource(std::shared_ptr<native::EtwEventSink> sink,
                    std::vector<native::EtwEvent> events, std::optional<Error> fails_with,
                    Fails fails)
      : sink_(std::move(sink)),
        events_(std::move(events)),
        fails_with_(std::move(fails_with)),
        fails_(fails) {}

  Result<void> Process() override {
    if (fails_with_ && fails_ == Fails::kBeforeEvents) {
      return std::unexpected(*fails_with_);
    }
    for (const native::EtwEvent& event : events_) {
      sink_->OnEvent(event);
    }
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return ended_; });
    return fails_with_ ? Result<void>(std::unexpected(*fails_with_)) : Result<void>();
  }
  void Close() noexcept override { End(); }
  void End() noexcept {
    const std::scoped_lock lock(mutex_);
    ended_ = true;
    changed_.notify_all();
  }

 private:
  std::shared_ptr<native::EtwEventSink> sink_;
  std::vector<native::EtwEvent> events_;
  std::optional<Error> fails_with_;
  Fails fails_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool ended_ = false;
};

// What the fake backend was asked, and what its session's stop does.
struct BackendState {
  std::atomic<int> starts{0};
  std::atomic<int> stops{0};
  std::atomic<int> stops_by_name{0};  // By the session itself.
  std::optional<Error> start_fails{};
  std::optional<Error> consumer_fails{};  // The consumer's failure,
  Fails fails = Fails::kBeforeEvents;     // and when it comes.
  native::EtwLosses lost_at_stop{};
  std::optional<Error> stop_fails{};
  bool open_throws = false;    // The session's Open throws std::bad_alloc.
  bool outlives_stop = false;  // The stop does not end the consumer: only its trace's close does.
};

class FakeRundownSession final : public TraceSession {
 public:
  FakeRundownSession(std::shared_ptr<BackendState> state, std::vector<native::EtwEvent> events)
      : state_(std::move(state)), events_(std::move(events)) {}

  Result<std::shared_ptr<TraceSource>> Open(std::shared_ptr<native::EtwEventSink> sink) override {
    if (state_->open_throws) {
      throw std::bad_alloc();
    }
    source_ = std::make_shared<FakeRundownSource>(std::move(sink), events_, state_->consumer_fails,
                                                  state_->fails);
    return std::shared_ptr<TraceSource>(source_);
  }
  Result<std::optional<Error>> EnableProviders() override { return std::nullopt; }
  Result<void> Flush() override { return {}; }
  Result<void> EnableFilterEvents() override { return {}; }
  Result<native::EtwLosses> Losses() override { return native::EtwLosses{}; }
  Result<void> StopByName() override {
    state_->stops_by_name.fetch_add(1);
    return {};
  }
  Result<native::EtwLosses> Stop() override {
    if (source_ && !state_->outlives_stop) {
      source_->End();
    }
    state_->stops.fetch_add(1);
    if (state_->stop_fails) {
      return std::unexpected(*state_->stop_fails);
    }
    return state_->lost_at_stop;
  }

 private:
  std::shared_ptr<BackendState> state_;
  std::vector<native::EtwEvent> events_;
  std::shared_ptr<FakeRundownSource> source_;
};

class FakeRundownBackend final : public SessionBackend {
 public:
  FakeRundownBackend(std::shared_ptr<BackendState> state, std::vector<native::EtwEvent> events)
      : state_(std::move(state)), events_(std::move(events)) {}

  bool Elevated() override { return true; }
  Result<std::unique_ptr<TraceSession>> Start(const SessionSpec& /*spec*/) override {
    state_->starts.fetch_add(1);
    if (state_->start_fails) {
      return std::unexpected(*state_->start_fails);
    }
    return std::make_unique<FakeRundownSession>(state_, events_);
  }
  Result<void> StopByName(const SessionSpec& /*spec*/) override { return {}; }

 private:
  std::shared_ptr<BackendState> state_;
  std::vector<native::EtwEvent> events_;
};

}  // namespace qi::etw::test
