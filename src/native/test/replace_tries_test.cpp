// The tries of a replace: which failures are tried again, how often, and the stop between two; and
// where MoveOrKeep puts a file, over a folder that answers as MoveFileExW.

#include "replace_tries.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <cstdint>
#include <functional>
#include <set>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"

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
  std::stop_source stop{};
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

// A finished file mock.csv.tmp in a folder. The errors are those MoveFileExW gives (Windows:
// ReplacingFileTest.TheMovesErrorsTellWhichFileIsInUse).
struct MockFolder {
  int moves = 0;
  int held_until = 0;              // The moves up to this one find the finished file held.
  int open_until = 0;              // The moves up to this one find mock.csv open.
  std::set<std::wstring> names{};  // The files there.
  std::function<void()> before_move = [] {};
  std::stop_source stop{};

  [[nodiscard]] Result<std::wstring> Put() {
    return MoveOrKeep(L"mock.csv.tmp", L"mock.csv", stop.get_token(),
                      [this](const std::wstring& to, bool replace) { return Move(to, replace); });
  }

  [[nodiscard]] std::uint32_t Move(const std::wstring& to, bool replace) {
    ++moves;
    before_move();
    if (moves <= held_until) {
      return ERROR_SHARING_VIOLATION;
    }
    if (names.contains(to)) {
      if (!replace) {
        return ERROR_ALREADY_EXISTS;
      }
      if (moves <= open_until) {
        return ERROR_ACCESS_DENIED;
      }
    }
    names.insert(to);
    return ERROR_SUCCESS;
  }
};

constexpr int kAlways = 1'000'000;

TEST(MoveOrKeepTest, ATargetThatStaysOpenKeepsTheFileUnderAnotherName) {
  MockFolder folder{.open_until = kAlways, .names = {L"mock.csv", L"mock (2).csv"}};
  EXPECT_EQ(folder.Put().value_or(L""), L"mock (3).csv");
  EXPECT_EQ(folder.moves, (2 * kReplaceTries) + 3)
      << "the target's tries twice, and which file is in use";
}

TEST(MoveOrKeepTest, ATargetDeletedMeanwhileLeavesItsNameToTheFile) {
  MockFolder folder{.open_until = kAlways, .names = {L"mock.csv"}};
  folder.before_move = [&folder] {
    if (folder.moves == kReplaceTries + 1) {
      folder.names.clear();
    }
  };
  EXPECT_EQ(folder.Put().value_or(L""), L"mock.csv");
  EXPECT_EQ(folder.names, std::set<std::wstring>{L"mock.csv"});
}

// Held through the target's tries, then let go, without and with a file at the target.
TEST(MoveOrKeepTest, AHeldFileThatIsLetGoTakesItsOwnName) {
  for (const std::set<std::wstring>& names :
       {std::set<std::wstring>{}, std::set<std::wstring>{L"mock.csv"}}) {
    MockFolder folder{.held_until = kReplaceTries + 3, .names = names};
    EXPECT_EQ(folder.Put().value_or(L""), L"mock.csv") << names.size();
    EXPECT_EQ(folder.names, std::set<std::wstring>{L"mock.csv"}) << names.size();
  }
}

TEST(MoveOrKeepTest, AFileThatStaysHeldIsTheOneNamed) {
  MockFolder folder{.held_until = kAlways};
  const Result<std::wstring> put = folder.Put();
  ASSERT_FALSE(put);
  EXPECT_EQ(put.error().code(), std::uint32_t{ERROR_SHARING_VIOLATION});
  EXPECT_NE(put.error().ToString().find(L"mock.csv.tmp"), std::wstring::npos);
  EXPECT_EQ(folder.moves, 2 * kReplaceTries);
}

// A stop in each move to the target, in the one that finds (2) taken, and between the tries of (3).
TEST(MoveOrKeepTest, AStopAfterTheTargetsTriesTakesNoOtherName) {
  constexpr int kLast = (2 * kReplaceTries) + 3;
  for (int last = 1; last <= kLast; ++last) {
    MockFolder folder{.open_until = kAlways, .names = {L"mock.csv", L"mock (2).csv"}};
    folder.before_move = [&folder, last] {
      if (folder.moves == kLast) {
        folder.held_until = kLast;
      }
      if (folder.moves == last) {
        folder.stop.request_stop();
      }
    };
    const Result<std::wstring> put = folder.Put();
    ASSERT_FALSE(put) << last;
    EXPECT_EQ(put.error().code(), std::uint32_t{ERROR_CANCELLED}) << last;
    EXPECT_EQ(folder.moves, last);
    EXPECT_EQ(folder.names.size(), 2U) << last;
  }
}

}  // namespace
}  // namespace qi::native
