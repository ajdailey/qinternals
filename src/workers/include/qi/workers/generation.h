#pragma once

#include <cstdint>

namespace qi::workers {

// The generation counter of one controller operation, used on the controller's thread only. A
// controller takes Next() when it starts the operation, the worker carries the value, and the
// dispatched result is applied only while IsCurrent: a result of a canceled or replaced run is
// dropped.
class Generation {
 public:
  std::uint64_t Next() noexcept { return ++current_; }
  [[nodiscard]] bool IsCurrent(std::uint64_t generation) const noexcept {
    return generation == current_;
  }
  [[nodiscard]] std::uint64_t current() const noexcept { return current_; }

 private:
  std::uint64_t current_ = 0;
};

}  // namespace qi::workers
