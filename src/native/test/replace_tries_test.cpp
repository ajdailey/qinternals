// The tries of a replace: which failures are tried again, how often, and the stop between two.

#include "replace_tries.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <cstdint>
#include <stop_token>

namespace qi::native {
namespace {

constexpr std::uint32_t kInUse{ERROR_SHARING_VIOLATION};

TEST(ReplaceTriesTest, OnlyAFileInUseIsTriedAgainAndNotForEver) {
  int tries = 0;
  const auto count_of = [&tries](std::uint32_t code) {
    tries = 0;
    EXPECT_EQ(TryWhileInUse({}, [&tries, code] { return ++tries, code; }), code);
    return tries;
  };
  EXPECT_EQ(count_of(ERROR_SUCCESS), 1);
  EXPECT_EQ(count_of(ERROR_FILE_NOT_FOUND), 1);
  EXPECT_EQ(count_of(kInUse), kReplaceTries);
  EXPECT_EQ(count_of(ERROR_ACCESS_DENIED), kReplaceTries);
}

TEST(ReplaceTriesTest, AFileThatIsClosedMeanwhileSucceeds) {
  constexpr int kClosedAt = 3;
  int tries = 0;
  EXPECT_EQ(TryWhileInUse({},
                          [&tries]() -> std::uint32_t {
                            return ++tries == kClosedAt ? ERROR_SUCCESS : kInUse;
                          }),
            std::uint32_t{ERROR_SUCCESS});
  EXPECT_EQ(tries, kClosedAt);
}

TEST(ReplaceTriesTest, AStopBetweenTwoTriesEndsThem) {
  constexpr int kStoppedAt = 3;
  int tries = 0;
  std::stop_source stop;
  EXPECT_EQ(TryWhileInUse(stop.get_token(),
                          [&tries, &stop] {
                            if (++tries == kStoppedAt) {
                              stop.request_stop();
                            }
                            return kInUse;
                          }),
            std::uint32_t{ERROR_CANCELLED});
  EXPECT_EQ(tries, kStoppedAt);
}

}  // namespace
}  // namespace qi::native
