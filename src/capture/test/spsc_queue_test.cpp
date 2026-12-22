// SpscQueue: bounded, order kept, nothing lost below capacity; one producer and one consumer on
// Workers threads, capacity 1 to large, the seed printed so a failing run repeats.

#include "qi/capture/spsc_queue.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <vector>

#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

constexpr std::chrono::seconds kBound{30};
constexpr std::uint32_t kYieldOneIn = 64;  // Each side yields at random, one step in this many.
constexpr std::uint64_t kStressCount = 200000;
constexpr std::size_t kLargeCapacity = std::size_t{1} << 16;

TEST(SpscQueueTest, AFullQueueRefusesAndAnEmptyOneHasNothing) {
  SpscQueue<std::uint64_t> queue(3);
  EXPECT_FALSE(queue.TryPop().has_value());
  EXPECT_TRUE(queue.TryPush(1));
  EXPECT_TRUE(queue.TryPush(2));
  EXPECT_TRUE(queue.TryPush(3));
  EXPECT_FALSE(queue.TryPush(4));
  EXPECT_EQ(queue.SizeApprox(), 3U);
  EXPECT_EQ(queue.TryPop(), std::optional<std::uint64_t>(1));
  EXPECT_TRUE(queue.TryPush(4));
  for (const std::uint64_t expected : {2, 3, 4}) {
    EXPECT_EQ(queue.TryPop(), std::optional<std::uint64_t>(expected));
  }
  EXPECT_FALSE(queue.TryPop().has_value());
  EXPECT_THROW(SpscQueue<std::uint64_t>(0), std::invalid_argument);
}

// The producer pushes 0..count-1, retrying when full; the consumer pops until it has them all. With
// `count` at most the capacity the producer never meets a full queue.
struct StressCase {
  std::size_t capacity;
  std::uint64_t count;
};

void Stress(const StressCase& stress, std::uint32_t seed) {
  const std::size_t capacity = stress.capacity;
  const std::uint64_t count = stress.count;
  SCOPED_TRACE(testing::Message() << "capacity " << capacity << ", seed " << seed);
  test_support::RecordingLogSink log;
  SpscQueue<std::uint64_t> queue(capacity);
  std::atomic<std::uint64_t> full{0};
  std::atomic<bool> producer_done{false};
  std::atomic<bool> consumer_done{false};
  std::atomic<std::uint64_t> out_of_order{0};
  std::atomic<std::uint64_t> received{0};
  {
    workers::Workers workers({}, log);
    workers.Dedicated(L"test-producer", [&](const std::stop_token& stop) {
      std::mt19937 random(seed);
      for (std::uint64_t value = 0; value < count && !stop.stop_requested();) {
        if (queue.TryPush(value)) {
          ++value;
          if (random() % kYieldOneIn == 0) {
            std::this_thread::yield();
          }
        } else {
          full.fetch_add(1);
          std::this_thread::yield();
        }
      }
      producer_done.store(true);
    });
    workers.Dedicated(L"test-consumer", [&](const std::stop_token& stop) {
      std::mt19937 random(seed + 1);
      std::uint64_t next = 0;
      while (next < count && !stop.stop_requested()) {
        if (const std::optional<std::uint64_t> value = queue.TryPop()) {
          if (*value != next) {
            out_of_order.fetch_add(1);
          }
          next = *value + 1;
          received.fetch_add(1);
          if (random() % kYieldOneIn == 0) {
            std::this_thread::yield();
          }
        } else {
          std::this_thread::yield();
        }
      }
      consumer_done.store(true);
    });
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while ((!producer_done.load() || !consumer_done.load()) &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_TRUE(producer_done.load());
  EXPECT_TRUE(consumer_done.load());
  EXPECT_EQ(received.load(), count);
  EXPECT_EQ(out_of_order.load(), 0U);
  if (count <= capacity) {
    EXPECT_EQ(full.load(), 0U);
  }
}

TEST(SpscQueueTest, OneProducerAndOneConsumerKeepOrderAtEveryCapacity) {
  const std::uint32_t seed = std::random_device()();
  std::cout << "SpscQueueTest seed " << seed << '\n';
  for (const std::size_t capacity :
       {std::size_t{1}, std::size_t{2}, std::size_t{7}, std::size_t{1024}, kLargeCapacity}) {
    Stress({.capacity = capacity, .count = kStressCount}, seed);
  }
}

TEST(SpscQueueTest, BelowCapacityTheProducerNeverMeetsAFullQueue) {
  const std::uint32_t seed = std::random_device()();
  std::cout << "SpscQueueTest seed " << seed << '\n';
  Stress({.capacity = kLargeCapacity, .count = kLargeCapacity}, seed);
}

}  // namespace
}  // namespace qi::capture
