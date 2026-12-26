// EnableWithStackFilter: a provider whose stack filter is refused is enabled without it, and any
// other failure stands.

#include "qi/etw/session.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;       // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER

[[nodiscard]] Error Refused() { return Error::Win32(kErrorInvalidParameter, L"mock filter"); }
[[nodiscard]] Error Denied() { return Error::Win32(kErrorAccessDenied, L"mock enable"); }

// The providers asked for, and what enabling one with a filter and one without returns.
struct Calls {
  std::optional<Error> filtered{};
  std::optional<Error> plain{};
  std::vector<std::size_t> filter_sizes{};

  Result<std::optional<Error>> Enable(const native::EtwProvider& provider) {
    return EnableWithStackFilter(provider, [this](const native::EtwProvider& asked) {
      filter_sizes.push_back(asked.stack_events.size());
      const std::optional<Error>& failure = asked.stack_events.empty() ? plain : filtered;
      return failure ? Result<void>(std::unexpected(*failure)) : Result<void>();
    });
  }
};

[[nodiscard]] native::EtwProvider Filtered() { return {.stacks = true, .stack_events = {1, 2}}; }

TEST(StackFilterTest, AFilterTakenIsNotAskedForAgain) {
  Calls calls;
  const Result<std::optional<Error>> enabled = calls.Enable(Filtered());
  ASSERT_TRUE(enabled.has_value());
  EXPECT_FALSE(enabled->has_value());
  EXPECT_EQ(calls.filter_sizes, std::vector<std::size_t>{2});
}

TEST(StackFilterTest, ARefusedFilterIsLeftOutAndReturned) {
  Calls calls{.filtered = Refused()};
  const Result<std::optional<Error>> enabled = calls.Enable(Filtered());
  ASSERT_TRUE(enabled.has_value());
  EXPECT_EQ(*enabled, Refused());
  EXPECT_EQ(calls.filter_sizes, (std::vector<std::size_t>{2, 0}));
}

TEST(StackFilterTest, AProviderThatFailsWithoutTheFilterFails) {
  Calls calls{.filtered = Refused(), .plain = Denied()};
  const Result<std::optional<Error>> enabled = calls.Enable(Filtered());
  ASSERT_FALSE(enabled.has_value());
  EXPECT_EQ(enabled.error(), Denied());
}

TEST(StackFilterTest, AProviderWithoutAFilterIsAskedForOnce) {
  Calls calls{.plain = Denied()};
  EXPECT_FALSE(calls.Enable({}).has_value());
  EXPECT_EQ(calls.filter_sizes, std::vector<std::size_t>{0});
}

}  // namespace
}  // namespace qi::etw
