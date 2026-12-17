// CheckQueue: the order of the checks, the lazy limit, and where a dropped request leaves its
// check.

#include "check_queue.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>

#include "facts_cache.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::detail {
namespace {

using native::RevocationMode;

constexpr Wanted kSignature{
    .signature = true, .version = false, .mode = RevocationMode::kCacheOnly};
constexpr Wanted kVersion{.signature = false, .version = true, .mode = RevocationMode::kCacheOnly};
constexpr Wanted kOnline{.signature = true, .version = false, .mode = RevocationMode::kOnline};

[[nodiscard]] Waiter WaiterOf(std::uint64_t id) { return {.id = id, .done = {}}; }

TEST(CheckQueueTest, NormalChecksComeFirstAndLazyOnesAreLimited) {
  CheckQueue queue(1);
  EXPECT_FALSE(queue.CanStart());
  queue.Add(L"lazy1", kSignature, true, WaiterOf(1));
  queue.Add(L"lazy2", kSignature, true, WaiterOf(2));
  queue.Add(L"normal", kSignature, false, WaiterOf(3));
  EXPECT_EQ(queue.waiting(), 3U);
  EXPECT_EQ(queue.Start()->path, L"normal");
  const std::shared_ptr<Check> lazy = queue.Start();
  EXPECT_EQ(lazy->path, L"lazy1");
  EXPECT_FALSE(queue.CanStart()) << "one lazy check runs";
  EXPECT_EQ(queue.Finish(lazy).size(), 1U);
  EXPECT_TRUE(queue.CanStart());
}

TEST(CheckQueueTest, RequestsForOnePathWaitTogether) {
  CheckQueue queue(1);
  queue.Add(L"a", kSignature, true, WaiterOf(1));
  queue.Add(L"b", kSignature, false, WaiterOf(2));
  queue.Add(L"a", kVersion, false, WaiterOf(3));  // Now a normal check for both facts.
  queue.Add(L"a", kOnline, false, WaiterOf(4));   // Another mode is another check.
  EXPECT_EQ(queue.waiting(), 3U);
  EXPECT_EQ(queue.Start()->path, L"b");
  const std::shared_ptr<Check> both = queue.Start();
  EXPECT_EQ(both->path, L"a");
  EXPECT_FALSE(both->lazy);
  EXPECT_TRUE(both->wanted.signature && both->wanted.version);
  EXPECT_EQ(both->waiters.size(), 2U);
  EXPECT_EQ(queue.Start()->wanted.mode, RevocationMode::kOnline);
}

TEST(CheckQueueTest, ACheckJoinsOneThatCoversItForTheSameFile) {
  CheckQueue queue(1);
  const paths::FileIdentity file{.volume_serial = 1, .file_id = {}, .last_write = 1, .size = 1};
  queue.Add(L"a", kSignature, false, WaiterOf(1));
  queue.Add(L"b", kSignature, false, WaiterOf(2));
  queue.Add(L"c", kOnline, false, WaiterOf(3));
  queue.Add(L"d", kVersion, false, WaiterOf(4));
  const std::shared_ptr<Check> first = queue.Start();
  EXPECT_FALSE(queue.Join(*first, file));
  const std::shared_ptr<Check> same = queue.Start();
  EXPECT_TRUE(queue.Join(*same, file));
  EXPECT_TRUE(queue.Finish(same).empty());
  EXPECT_FALSE(queue.Join(*queue.Start(), file)) << "another mode";
  EXPECT_FALSE(queue.Join(*queue.Start(), file)) << "the version is not read there";
  EXPECT_EQ(queue.Finish(first).size(), 2U);
}

TEST(CheckQueueTest, ANormalCheckJoinsNoLazyOne) {
  CheckQueue queue(2);
  const paths::FileIdentity file{.volume_serial = 1, .file_id = {}, .last_write = 1, .size = 1};
  queue.Add(L"lazy", kSignature, true, WaiterOf(1));
  EXPECT_FALSE(queue.Join(*queue.Start(), file));
  queue.Add(L"normal", kSignature, false, WaiterOf(2));
  const std::shared_ptr<Check> normal = queue.Start();
  EXPECT_FALSE(queue.Join(*normal, file));
  queue.Add(L"lazy2", kSignature, true, WaiterOf(3));
  EXPECT_TRUE(queue.Join(*queue.Start(), file)) << "a lazy check joins either";
  queue.Add(L"normal2", kSignature, false, WaiterOf(4));
  EXPECT_TRUE(queue.Join(*queue.Start(), file));
  EXPECT_EQ(queue.Finish(normal).size() + queue.Clear().size(), 4U);
}

TEST(CheckQueueTest, DroppingTheLastRequestDropsAWaitingCheck) {
  CheckQueue queue(1);
  queue.Add(L"a", kSignature, true, WaiterOf(1));
  queue.Add(L"a", kSignature, true, WaiterOf(2));
  EXPECT_TRUE(queue.Drop(1));
  EXPECT_FALSE(queue.Drop(1));
  EXPECT_TRUE(queue.CanStart());
  EXPECT_TRUE(queue.Drop(2));
  EXPECT_FALSE(queue.CanStart());
  queue.Add(L"a", kSignature, false, WaiterOf(3));
  const std::shared_ptr<Check> running = queue.Start();
  EXPECT_TRUE(queue.Drop(3));
  EXPECT_TRUE(queue.Finish(running).empty());
  queue.Add(L"a", kSignature, false, WaiterOf(4));
  queue.Add(L"b", kSignature, true, WaiterOf(1));
  static_cast<void>(queue.Start());
  EXPECT_EQ(queue.Clear().size(), 2U) << "the running check's and the waiting one's";
  EXPECT_FALSE(queue.CanStart());
}

}  // namespace
}  // namespace qi::enrich::detail
