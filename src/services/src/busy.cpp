#include "qi/services/busy.h"

#include <cstddef>
#include <memory>
#include <utility>

namespace qi::services {

BusyGuard ActivityCounts::Enter(const std::shared_ptr<ActivityCounts>& counts, std::size_t kind,
                                Busy busy) {
  ++counts->in_flight_.at(kind);
  ++(busy == Busy::kBusy ? counts->busy_ : counts->background_);
  return {counts, kind, busy};
}

BusyGuard::BusyGuard(BusyGuard&& other) noexcept
    : counts_(std::move(other.counts_)), kind_(other.kind_), busy_(other.busy_) {}

BusyGuard& BusyGuard::operator=(BusyGuard&& other) noexcept {
  if (this != &other) {
    Release();
    counts_ = std::move(other.counts_);
    kind_ = other.kind_;
    busy_ = other.busy_;
  }
  return *this;
}

void BusyGuard::Release() noexcept {
  const std::shared_ptr<ActivityCounts> counts = std::exchange(counts_, nullptr);
  if (!counts) {
    return;
  }
  // Enter checked the kind, and the vector never changes size: at() does not throw here.
  --counts->in_flight_.at(kind_);
  --(busy_ == Busy::kBusy ? counts->busy_ : counts->background_);
}

}  // namespace qi::services
