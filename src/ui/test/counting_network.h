// The GUI tests' NetworkService: the real one over this system's tables and lookups, counting the
// calls a hidden list must not make. Count starts no session: a test scripts the updates, so the
// GUI lane needs no ETW session and no elevation.

#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/workers/dispatcher.h"

namespace qi::ui::test {

class CountingNetwork final : public services::NetworkService {
 public:
  // `real` takes every call but Count and StopCounting; `dispatcher` delivers the scripted
  // updates and outlives this object.
  CountingNetwork(std::unique_ptr<services::NetworkService> real, workers::Dispatcher& dispatcher)
      : real_(std::move(real)), dispatcher_(&dispatcher) {}

  [[nodiscard]] services::Ticket Take(
      std::uint64_t generation, services::BusyGuard busy,
      services::Completion<std::shared_ptr<const snapshot::EndpointSnapshot>> done) override {
    ++takes_;
    return real_->Take(generation, std::move(busy), std::move(done));
  }
  void Watch(
      std::chrono::milliseconds interval, std::uint64_t generation,
      services::Updates<std::shared_ptr<const snapshot::EndpointSnapshot>> updates) override {
    ++watches_;
    watching_ = true;
    real_->Watch(interval, generation, std::move(updates));
  }
  void StopWatching() override {
    watching_ = false;
    real_->StopWatching();
  }
  [[nodiscard]] services::Ticket Arrange(
      services::NetworkArrangeRequest request, std::uint64_t generation, services::BusyGuard busy,
      services::Completion<std::shared_ptr<const services::NetworkRows>> done) override {
    return real_->Arrange(std::move(request), generation, std::move(busy), std::move(done));
  }
  [[nodiscard]] services::Ticket Resolve(
      std::vector<snapshot::IpAddress> addresses, std::uint64_t generation,
      services::Completion<std::shared_ptr<const services::AddressNameMap>> done) override {
    ++resolves_;
    return real_->Resolve(std::move(addresses), generation, std::move(done));
  }
  void Count(std::chrono::milliseconds /*interval*/, std::uint64_t generation,
             services::Updates<services::CounterUpdate> updates) override {
    ++counts_;
    counting_ = true;
    generation_ = generation;
    updates_ = std::make_shared<services::Updates<services::CounterUpdate>>(std::move(updates));
  }
  void StopCounting() override { counting_ = false; }

  // Posts `update` to the last Count's updates, as the session's timer delivers one; nothing
  // while no Count runs.
  void Script(services::CounterUpdate update) {
    if (!counting_ || !updates_) {
      return;
    }
    dispatcher_->Post(L"scripted counters",
                      [updates = updates_, generation = generation_,
                       delivered = std::move(update)] { (*updates)(generation, delivered); });
  }

  // Calls made so far.
  [[nodiscard]] int takes() const noexcept { return takes_; }
  [[nodiscard]] int watches() const noexcept { return watches_; }
  [[nodiscard]] int counts() const noexcept { return counts_; }
  [[nodiscard]] int resolves() const noexcept { return resolves_; }
  [[nodiscard]] bool watching() const noexcept { return watching_; }
  [[nodiscard]] bool counting() const noexcept { return counting_; }

 private:
  std::unique_ptr<services::NetworkService> real_;
  workers::Dispatcher* dispatcher_;
  int takes_ = 0;
  int watches_ = 0;
  int counts_ = 0;
  int resolves_ = 0;
  bool watching_ = false;
  bool counting_ = false;
  std::uint64_t generation_ = 0;
  std::shared_ptr<services::Updates<services::CounterUpdate>> updates_;
};

}  // namespace qi::ui::test
