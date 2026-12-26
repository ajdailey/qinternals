// The memory limit of a handle search's rows.

#include "found_bytes.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>

#include "qi/services/handle_service.h"

namespace qi::services::detail {
namespace {

TEST(FoundBytesTest, TheLastRowWithinTheLimitIsTakenAndTheNextIsNot) {
  constexpr std::size_t kRows = 10;
  constexpr std::size_t kLength = 32'000;
  FoundHandle row;
  row.name.assign(kLength, L'x');
  row.nt_name = row.name;
  FoundBytes bytes(kRows * (sizeof(FoundHandle) + (2 * kLength * sizeof(wchar_t))));
  for (std::size_t i = 0; i < kRows; ++i) {
    EXPECT_TRUE(bytes.Add(row));
  }
  EXPECT_FALSE(bytes.Add(FoundHandle()));
}

}  // namespace
}  // namespace qi::services::detail
