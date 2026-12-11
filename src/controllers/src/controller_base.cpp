#include "qi/controllers/controller_base.h"

#include <cstddef>
#include <cstdint>
#include <memory>

#include "qi/services/busy.h"
#include "qi/workers/generation.h"

namespace qi::controllers {

ControllerBase::ControllerBase(std::size_t operation_kinds)
    : generations_(operation_kinds),
      counts_(std::make_shared<services::ActivityCounts>(operation_kinds)) {}

bool ControllerBase::IsCurrent(std::size_t kind, std::uint64_t generation) const {
  return !stopped_ && generations_.at(kind).IsCurrent(generation);
}

void ControllerBase::MarkStopped() {
  stopped_ = true;
  for (workers::Generation& generation : generations_) {
    static_cast<void>(generation.Next());
  }
}

}  // namespace qi::controllers
