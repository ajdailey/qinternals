// The tries of a replace: which failures are tried again, how often, and the stop between two; and
// where MoveOrKeep puts a file, over a folder that answers as MoveFileExW.

#include "replace_tries.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <set>
#include <stop_token>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/native/replacing_file.h"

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

[[nodiscard]] FinishedFile Finished(std::function<std::uint32_t(const std::wstring&, bool)> move) {
  return {.temporary = L"mock.csv.tmp", .move = std::move(move)};
}

// A finished file mock.csv.tmp in a folder. The errors are those MoveFileExW gives (Windows:
// ReplacingFileTest.TheMovesErrorsTellWhichFileIsInUse). The time is that of the pauses alone.
struct MockFolder {
  int moves = 0;
  int held_until = 0;              // The moves up to this one find the finished file held.
  int open_until = 0;              // The moves up to this one find mock.csv open.
  std::set<std::wstring> names{};  // The files there.
  std::function<void()> before_move = [] {};
  std::stop_source stop{};
  std::chrono::milliseconds elapsed{};

  [[nodiscard]] Result<PlacedFile> Put() {
    return MoveOrKeep(
        Finished([this](const std::wstring& to, bool replace) { return Move(to, replace); }),
        L"mock.csv", stop.get_token(),
        {.now = [this] { return std::chrono::steady_clock::time_point(elapsed); },
         .pause = [this] { elapsed += kRetryPause; }});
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
// The moves of a file that stays held: the first try after the replace's follows without a pause.
constexpr int kHeldMoves = static_cast<int>(kHeldBound / kRetryPause) + 2;

[[nodiscard]] PlacedFile OwnName() { return {.path = L"mock.csv"}; }
[[nodiscard]] PlacedFile StillHeld() { return {.path = L"mock.csv.tmp", .held = true}; }

TEST(MoveOrKeepTest, ATargetThatStaysOpenKeepsTheFileUnderAnotherName) {
  MockFolder folder{.open_until = kAlways, .names = {L"mock.csv", L"mock (2).csv"}};
  EXPECT_EQ(folder.Put().value_or(PlacedFile{}), PlacedFile{.path = L"mock (3).csv"});
  EXPECT_EQ(folder.moves, (2 * kReplaceTries) + 3)
      << "the target's tries twice, and which file is in use";
  EXPECT_EQ(folder.elapsed, 2 * (kReplaceTries - 1) * kRetryPause);
}

TEST(MoveOrKeepTest, ATargetDeletedMeanwhileLeavesItsNameToTheFile) {
  MockFolder folder{.open_until = kAlways, .names = {L"mock.csv"}};
  folder.before_move = [&folder] {
    if (folder.moves == kReplaceTries + 1) {
      folder.names.clear();
    }
  };
  EXPECT_EQ(folder.Put().value_or(PlacedFile{}), OwnName());
  EXPECT_EQ(folder.names, std::set<std::wstring>{L"mock.csv"});
}

// Held through the target's tries and longer, up to the last try, without and with a file at the
// target.
TEST(MoveOrKeepTest, AHeldFileThatIsLetGoTakesItsOwnName) {
  for (const int held : {kReplaceTries + 3, kHeldMoves / 2, kHeldMoves - 1}) {
    for (const std::set<std::wstring>& names :
         {std::set<std::wstring>{}, std::set<std::wstring>{L"mock.csv"}}) {
      MockFolder folder{.held_until = held, .names = names};
      EXPECT_EQ(folder.Put().value_or(PlacedFile{}), OwnName()) << held << ' ' << names.size();
      EXPECT_EQ(folder.names, std::set<std::wstring>{L"mock.csv"}) << held << ' ' << names.size();
    }
  }
}

// The finished file is let go while the target is open: the target has its own tries, no more.
TEST(MoveOrKeepTest, AnOpenTargetBehindAHeldFileWaitsNoLonger) {
  constexpr int kHeld = kHeldMoves / 2;
  MockFolder folder{.held_until = kHeld, .open_until = kAlways, .names = {L"mock.csv"}};
  EXPECT_EQ(folder.Put().value_or(PlacedFile{}), PlacedFile{.path = L"mock (2).csv"});
  EXPECT_EQ(folder.moves, kHeld + 1 + kReplaceTries + 1);
}

TEST(MoveOrKeepTest, AFileThatStaysHeldKeepsItsTemporaryName) {
  for (const std::set<std::wstring>& names :
       {std::set<std::wstring>{}, std::set<std::wstring>{L"mock.csv"}}) {
    MockFolder folder{.held_until = kAlways, .names = names};
    EXPECT_EQ(folder.Put().value_or(PlacedFile{}), StillHeld()) << names.size();
    EXPECT_EQ(folder.names, names);
    EXPECT_EQ(folder.moves, kHeldMoves) << names.size();
    EXPECT_EQ(folder.elapsed, kHeldBound) << names.size();
  }
}

// Held again from the first free name on: the bound is one for all moves.
TEST(MoveOrKeepTest, AFileHeldAgainAtAFreeNameIsKeptToo) {
  MockFolder folder{.open_until = kAlways, .names = {L"mock.csv"}};
  folder.before_move = [&folder] {
    if (folder.moves == (2 * kReplaceTries) + 2) {
      folder.held_until = kAlways;
    }
  };
  EXPECT_EQ(folder.Put().value_or(PlacedFile{}), StillHeld());
  EXPECT_EQ(folder.elapsed, kHeldBound);
}

// The target and every name beside it are taken: the file is whole, so it stays, without a wait for
// each name.
TEST(MoveOrKeepTest, AFileWithoutAFreeNameKeepsItsTemporaryName) {
  constexpr int kNames = 999;
  MockFolder folder{.open_until = kAlways, .names = {L"mock.csv"}};
  for (int number = 2; number <= kNames; ++number) {
    folder.names.insert(std::format(L"mock ({}).csv", number));
  }
  EXPECT_EQ(folder.Put().value_or(PlacedFile{}), StillHeld());
  EXPECT_EQ(folder.names.size(), std::size_t{kNames});
  EXPECT_EQ(folder.elapsed, 2 * (kReplaceTries - 1) * kRetryPause);
}

// A name beside the target that is refused keeps the file. Any other error does not, nor does a
// stop at the last name.
TEST(MoveOrKeepTest, AFreeNameThatFailsKeepsTheFileOnlyWhenItIsRefused) {
  const auto put = [](std::uint32_t error, std::stop_source stop) {
    return MoveOrKeep(
        Finished([error, stop](const std::wstring& to, bool replace) mutable -> std::uint32_t {
          if (to == L"mock.csv") {
            return replace ? std::uint32_t{ERROR_ACCESS_DENIED}
                           : std::uint32_t{ERROR_ALREADY_EXISTS};
          }
          if (to == L"mock (999).csv") {
            stop.request_stop();
          }
          return error;
        }),
        L"mock.csv", stop.get_token(), {.pause = [] {}});
  };
  const std::stop_source never(std::nostopstate);
  EXPECT_EQ(put(ERROR_ACCESS_DENIED, never).value_or(PlacedFile{}), StillHeld());
  const Result<PlacedFile> full = put(ERROR_DISK_FULL, never);
  ASSERT_FALSE(full);
  EXPECT_EQ(full.error().code(), std::uint32_t{ERROR_ACCESS_DENIED}) << "the replace's error";
  const Result<PlacedFile> stopped = put(ERROR_ALREADY_EXISTS, std::stop_source());
  ASSERT_FALSE(stopped);
  EXPECT_EQ(stopped.error().code(), std::uint32_t{ERROR_CANCELLED});
}

// The tries of a refused name are counted without those of the held file before them.
TEST(MoveOrKeepTest, ANameDeniedAfterAHeldFileHasItsOwnTries) {
  int moves = 0;
  const Result<PlacedFile> put =
      MoveOrKeep(Finished([&moves](const std::wstring& /*to*/, bool /*replace*/) -> std::uint32_t {
                   constexpr int kHeld = 2 * kReplaceTries;
                   ++moves;
                   if (moves <= kHeld) {
                     return ERROR_SHARING_VIOLATION;
                   }
                   return moves < kHeld + kReplaceTries ? std::uint32_t{ERROR_ACCESS_DENIED}
                                                        : std::uint32_t{ERROR_SUCCESS};
                 }),
                 L"mock.csv", {}, {.pause = [] {}});
  EXPECT_EQ(put.value_or(PlacedFile{}), OwnName());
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
    const Result<PlacedFile> put = folder.Put();
    ASSERT_FALSE(put) << last;
    EXPECT_EQ(put.error().code(), std::uint32_t{ERROR_CANCELLED}) << last;
    EXPECT_EQ(folder.moves, last);
    EXPECT_EQ(folder.names.size(), 2U) << last;
  }
}

// A stop in each move of a file that stays held, the last one included.
TEST(MoveOrKeepTest, AStopWhileTheFileIsHeldEndsTheWait) {
  for (int last = 1; last <= kHeldMoves; ++last) {
    MockFolder folder{.held_until = kAlways};
    folder.before_move = [&folder, last] {
      if (folder.moves == last) {
        folder.stop.request_stop();
      }
    };
    const Result<PlacedFile> put = folder.Put();
    ASSERT_FALSE(put) << last;
    EXPECT_EQ(put.error().code(), std::uint32_t{ERROR_CANCELLED}) << last;
    EXPECT_EQ(folder.moves, last);
  }
}

}  // namespace
}  // namespace qi::native
