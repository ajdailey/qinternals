// A DotNetService the tests complete through the ManualDispatcher as the real one posts. It records
// the thread of every call (ThreadCheck, fakes.h).

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/services/busy.h"
#include "qi/services/dotnet_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/dotnet.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {

class FakeDotNetService final : public services::DotNetService {
 public:
  FakeDotNetService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  services::Ticket Detect(
      std::vector<snapshot::DotNetQuery> processes, std::uint64_t generation,
      services::Completion<std::shared_ptr<const snapshot::DotNetResults>> done) override {
    check_->Check("Detect");
    batches_.push_back(std::move(processes));
    pending_.Take(generation, services::BusyGuard(), std::move(done));
    return pending_.Ticket();
  }

  // Completes the batch in flight with `result` for each of its processes.
  void Answer(const Result<bool>& result) {
    auto results = std::make_shared<snapshot::DotNetResults>();
    for (const snapshot::DotNetQuery& query : batches_.back()) {
      results->emplace(query.process, result);
    }
    static_cast<void>(pending_.Complete(
        *dispatcher_, std::shared_ptr<const snapshot::DotNetResults>(std::move(results))));
    static_cast<void>(dispatcher_->Drain());
  }
  void Fail(const Error& error) {
    static_cast<void>(pending_.Complete(*dispatcher_, std::unexpected(error)));
    static_cast<void>(dispatcher_->Drain());
  }
  [[nodiscard]] const std::vector<std::vector<snapshot::DotNetQuery>>& batches() const noexcept {
    return batches_;
  }
  [[nodiscard]] int cancels() const noexcept { return pending_.cancels(); }

 private:
  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::vector<std::vector<snapshot::DotNetQuery>> batches_;
  Pending<std::shared_ptr<const snapshot::DotNetResults>> pending_;
};

}  // namespace qi::controllers
