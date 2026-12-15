#include "qi/controllers/selection_query.h"

#include <cstdint>
#include <optional>

#include "qi/common/process_key.h"

namespace qi::controllers {

SelectionQuery::Followed SelectionQuery::Follow(const Target& target) {
  if (target == wanted_) {
    return Followed::kNothing;
  }
  const bool other_process = target.process != wanted_.process;
  wanted_ = target;
  if (!other_process) {
    return Followed::kSameProcess;
  }
  querying_ = false;
  queried_.reset();
  rest_until_ = 0;
  return Followed::kOtherProcess;
}

bool SelectionQuery::SetVisible(bool visible) {
  if (visible == visible_) {
    return false;
  }
  visible_ = visible;
  return true;
}

std::optional<ProcessKey> SelectionQuery::Due() const {
  if (!visible_ || querying_ || !wanted_.process) {
    return std::nullopt;
  }
  // The same process again: only for another mark, and after the rest.
  if (queried_ && queried_->process == wanted_.process &&
      (queried_->mark == wanted_.mark || wanted_.snapshot <= rest_until_)) {
    return std::nullopt;
  }
  return wanted_.process;
}

void SelectionQuery::Ended() {
  querying_ = false;
  const std::uint64_t elapsed = queried_ ? wanted_.snapshot - queried_->snapshot : 0;
  rest_until_ = wanted_.snapshot + elapsed + 1;
}

}  // namespace qi::controllers
