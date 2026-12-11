#pragma once

#include <gtest/gtest.h>

#include <optional>
#include <utility>

#include "qi/common/expected.h"

namespace qi::test_support {

// The value of `result`, or nullopt after a non-fatal test failure that prints the error. Compare
// the answer with the expected value (EXPECT_EQ(ValueOf(r), x)), so a failed call reads as a
// failure with its error instead of an exception.
template <typename T>
[[nodiscard]] std::optional<T> ValueOf(Result<T> result) {
  if (!result) {
    ADD_FAILURE() << result.error().ToString();
    return std::nullopt;
  }
  return std::move(*result);
}

}  // namespace qi::test_support
