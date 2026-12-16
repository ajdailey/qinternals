#pragma once

#include <expected>

#include "qi/common/expected.h"
#include "qi/native/kits_feedback.h"

namespace qi::native {

// Runs `call`, which reads the feedback setting. Under kOn, `set` gives the owner of a redirect
// (LocalMachineRedirect::Set), held until `call` has returned; when `set` fails, `call` never runs.
// Returns the failure of either. `call` reads its error code itself: the redirect's end can change
// the last error.
template <typename Set, typename Call>
[[nodiscard]] Result<void> CallHidingFeedback(KitsFeedback feedback, const Set& set,
                                              const Call& call) {
  if (feedback == KitsFeedback::kOff) {
    return call();
  }
  const auto redirect = set();
  if (!redirect) {
    return std::unexpected(redirect.error());
  }
  return call();
}

}  // namespace qi::native
