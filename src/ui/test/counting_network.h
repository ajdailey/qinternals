// The GUI tests' NetworkService: the real one over this system's tables and lookups, counting the
// calls a hidden list must not make and, once asked, keeping each arrangement's rows. The counters
// session is CountingCounters' (counting_counters.h).

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::ui::test {

class CountingNetwork final : public services::NetworkService {
 public:
  // `real` takes every call.
  explicit CountingNetwork(std::unique_ptr<services::NetworkService> real)
      : real_(std::move(real)) {}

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
    ++arranges_;
    if (!recording_) {
      return real_->Arrange(std::move(request), generation, std::move(busy), std::move(done));
    }
    const std::size_t call = arranged_->size();
    arranged_->emplace_back();
    return real_->Arrange(std::move(request), generation, std::move(busy),
                          [arranged = arranged_, call, done = std::move(done)](
                              std::uint64_t delivered,
                              Result<std::shared_ptr<const services::NetworkRows>> result) mutable {
                            if (result) {
                              arranged->at(call) = *result;
                            }
                            done(delivered, std::move(result));
                          });
  }
  [[nodiscard]] services::Ticket Resolve(
      std::vector<snapshot::IpAddress> addresses, std::uint64_t generation,
      services::Completion<std::shared_ptr<const services::AddressNameMap>> done) override {
    ++resolves_;
    return real_->Resolve(std::move(addresses), generation, std::move(done));
  }

  // Calls made so far.
  [[nodiscard]] int takes() const noexcept { return takes_; }
  [[nodiscard]] int watches() const noexcept { return watches_; }
  [[nodiscard]] int resolves() const noexcept { return resolves_; }
  [[nodiscard]] std::size_t arranges() const noexcept { return arranges_; }
  // Keeps the rows of each Arrange call from here on; returns the index of the next call (0
  // first).
  [[nodiscard]] std::size_t RecordArrangements() noexcept {
    recording_ = true;
    recorded_from_ = arranges_;
    return arranges_;
  }
  // The rows of Arrange call `call`; null before RecordArrangements, before it completes, or when
  // it failed.
  [[nodiscard]] std::shared_ptr<const services::NetworkRows> arranged(std::size_t call) const {
    if (!recording_ || call < recorded_from_ || call - recorded_from_ >= arranged_->size()) {
      return nullptr;
    }
    return arranged_->at(call - recorded_from_);
  }
  [[nodiscard]] bool watching() const noexcept { return watching_; }

 private:
  std::unique_ptr<services::NetworkService> real_;
  int takes_ = 0;
  int watches_ = 0;
  int resolves_ = 0;
  std::size_t arranges_ = 0;
  bool recording_ = false;
  std::size_t recorded_from_ = 0;  // The first call arranged_ holds.
  // Each recorded Arrange call's rows; the completions run on the UI thread, as the calls do.
  std::shared_ptr<std::vector<std::shared_ptr<const services::NetworkRows>>> arranged_ =
      std::make_shared<std::vector<std::shared_ptr<const services::NetworkRows>>>();
  bool watching_ = false;
};

}  // namespace qi::ui::test
