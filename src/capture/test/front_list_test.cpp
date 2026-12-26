// FrontList: what it holds, and the cost of dropping its first items.

#include "front_list.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>

namespace qi::capture::detail {
namespace {

using Numbers = std::vector<int>;

[[nodiscard]] Numbers Of(const FrontList<int>& list) { return {list.begin(), list.end()}; }

TEST(FrontListTest, ItHoldsWhatWasNotDroppedInOrder) {
  FrontList<int> list;
  EXPECT_TRUE(list.empty());
  constexpr int kCount = 8;
  constexpr int kAdded = 9;
  constexpr std::ptrdiff_t kDropped = 6;
  for (int number = 0; number < kCount; ++number) {
    list.Insert(list.end(), number);
  }
  list.DropFront();
  EXPECT_EQ(list.Places(), std::size_t{kCount}) << "the dropped one is still held";
  EXPECT_EQ(Of(list), (Numbers{1, 2, 3, 4, 5, 6, 7}));
  EXPECT_EQ(list.front(), 1);
  EXPECT_EQ(list.At(2), 3);
  list.Insert(std::next(list.begin()), kAdded);
  EXPECT_EQ(Of(list), (Numbers{1, 9, 2, 3, 4, 5, 6, 7}));
  list.DropBefore(std::next(list.begin(), kDropped));
  EXPECT_EQ(Of(list), (Numbers{6, 7}));
  EXPECT_EQ(list.size(), 2U);
  list.DropBefore(list.end());
  EXPECT_TRUE(list.empty());
  EXPECT_EQ(Of(list), Numbers{});
  EXPECT_EQ(list.Places(), 0U);
}

// Counts the moves of all of them.
class Moved {
 public:
  Moved() = default;
  explicit Moved(std::size_t& moves) : moves_(&moves) {}
  Moved(const Moved&) = delete;
  Moved& operator=(const Moved&) = delete;
  Moved(Moved&& other) noexcept : moves_(std::exchange(other.moves_, nullptr)) { Count(); }
  Moved& operator=(Moved&& other) noexcept {
    moves_ = std::exchange(other.moves_, nullptr);
    Count();
    return *this;
  }
  ~Moved() = default;

 private:
  void Count() noexcept {
    if (moves_ != nullptr) {
      ++*moves_;
    }
  }

  std::size_t* moves_ = nullptr;
};

// As many come as are dropped, with many held: a key opened and closed in a loop.
TEST(FrontListTest, ADropDoesNotMoveEveryItemBehindIt) {
  constexpr std::size_t kHeld = 10'000;
  constexpr std::size_t kDrops = 20'000;
  constexpr std::size_t kMostPerDrop = 8;
  std::size_t moves = 0;
  FrontList<Moved> list;
  for (std::size_t i = 0; i < kHeld; ++i) {
    list.Insert(list.end(), Moved(moves));
  }
  moves = 0;
  for (std::size_t i = 0; i < kDrops; ++i) {
    list.Insert(list.end(), Moved(moves));
    list.DropFront();
  }
  EXPECT_EQ(list.size(), kHeld);
  EXPECT_LT(moves, kDrops * kMostPerDrop);
}

}  // namespace
}  // namespace qi::capture::detail
