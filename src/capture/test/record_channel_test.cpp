// RecordChannel loss accounting with a tiny queue and a synthetic producer: Dropped equals
// produced minus queued, each gap is marked once on the next record stored with its count, the
// trailing gap is readable, and the reasons are counted apart. Parts survive the byte ring's wrap.

#include "qi/capture/record_channel.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <vector>

#include "qi/capture/raw_record.h"
#include "qi/common/error.h"
#include "qi/native/testing/working_set.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorInvalidData = 13;
constexpr std::size_t kMebibyte = std::size_t{1} << 20U;
// Two records, room for their parts.
constexpr ChannelLimits kTwoRecords{.records = 2, .bytes = 1024, .max_record_bytes = 256};
// Records of 48 bytes: two fit in the 100-byte ring, the third does not.
constexpr std::size_t kPartBytes = 48;
constexpr ChannelLimits kSmallRing{.records = 64, .bytes = 100, .max_record_bytes = 64};
// A 64-byte ring that 24-byte parts wrap around.
constexpr std::size_t kWrappingBytes = 24;
constexpr std::uint8_t kWrapRounds = 20;
constexpr ChannelLimits kWrappingRing{.records = 4, .bytes = 64, .max_record_bytes = 64};
// A 32-byte limit per record that a 33-byte part passes.
constexpr std::size_t kOverLimit = 33;
constexpr ChannelLimits kLimited{.records = 8, .bytes = 256, .max_record_bytes = 32};
// The pushes of DroppedEqualsProducedMinusQueuedWithOneMarkerPerGap, cumulative.
constexpr std::uint64_t kFirstRun = 5;
constexpr std::uint64_t kSecondRun = 8;
constexpr std::uint64_t kThirdRun = 10;
constexpr std::uint64_t kFourthRun = 14;

[[nodiscard]] Draft Numbered(std::uint64_t n, std::span<const std::byte> name = {}) {
  Draft draft;
  draft.record.value = n;
  draft.parts.at(PartIndex(Part::kName)) = name;
  return draft;
}

struct Popped {
  RawRecord record;
  std::vector<std::byte> name;
};

[[nodiscard]] std::vector<Popped> Drain(RecordChannel& channel) {
  std::vector<Popped> popped;
  while (channel.TryPop([&popped](const RawRecord& record, const PartReader& parts) {
    popped.push_back({.record = record, .name = parts.Bytes(Part::kName)});
  })) {
  }
  return popped;
}

TEST(RecordChannelTest, DroppedEqualsProducedMinusQueuedWithOneMarkerPerGap) {
  RecordChannel channel(kTwoRecords);
  std::uint64_t produced = 0;
  std::uint64_t queued = 0;
  // Gap 1: 0 and 1 stored, 2-4 dropped; drain; 5 stored with the gap's count of 3.
  for (; produced < kFirstRun; ++produced) {
    channel.Push(Numbered(produced));
  }
  std::vector<Popped> first = Drain(channel);
  queued += first.size();
  // Gap 2: 5, 6 stored, 7 dropped; drain; then 8 stored with 1, and 9 with none.
  for (; produced < kSecondRun; ++produced) {
    channel.Push(Numbered(produced));
  }
  std::vector<Popped> second = Drain(channel);
  queued += second.size();
  for (; produced < kThirdRun; ++produced) {
    channel.Push(Numbered(produced));
  }
  std::vector<Popped> third = Drain(channel);
  queued += third.size();
  // A trailing gap: 10, 11 stored, 12 and 13 dropped, nothing after.
  for (; produced < kFourthRun; ++produced) {
    channel.Push(Numbered(produced));
  }
  queued += Drain(channel).size();

  const LossCounts losses = channel.Losses();
  EXPECT_EQ(losses.dropped, produced - queued);
  EXPECT_EQ(losses.dropped, 6U);
  EXPECT_EQ(losses.gaps, 3U);
  EXPECT_EQ(channel.TrailingGap(), 2U);
  ASSERT_EQ(second.size(), 2U);
  EXPECT_EQ(second.at(0).record.value, 5U);
  EXPECT_EQ(second.at(0).record.dropped_before, 3U);
  EXPECT_EQ(second.at(1).record.dropped_before, 0U);
  ASSERT_EQ(third.size(), 2U);
  EXPECT_EQ(third.at(0).record.value, 8U);
  EXPECT_EQ(third.at(0).record.dropped_before, 1U);
  EXPECT_EQ(third.at(1).record.dropped_before, 0U);
  // Sequences count stored records only, in order.
  EXPECT_EQ(first.at(0).record.sequence, 0U);
  EXPECT_EQ(second.at(0).record.sequence, 2U);
  EXPECT_EQ(third.at(1).record.sequence, 5U);
  EXPECT_EQ(losses.decode_failed, 0U);
  EXPECT_EQ(losses.oversized, 0U);
}

TEST(RecordChannelTest, AFullByteRingDropsLikeAFullQueue) {
  const std::array<std::byte, kPartBytes> name{};
  RecordChannel channel(kSmallRing);
  channel.Push(Numbered(0, name));
  channel.Push(Numbered(1, name));
  channel.Push(Numbered(2, name));  // 144 bytes would not fit in 100.
  EXPECT_EQ(channel.Losses().dropped, 1U);
  EXPECT_EQ(Drain(channel).size(), 2U);
  channel.Push(Numbered(3, name));
  const std::vector<Popped> after = Drain(channel);
  ASSERT_EQ(after.size(), 1U);
  EXPECT_EQ(after.at(0).record.dropped_before, 1U);
}

TEST(RecordChannelTest, PartsReadBackAcrossTheRingsWrap) {
  RecordChannel channel(kWrappingRing);
  for (std::uint8_t round = 0; round < kWrapRounds; ++round) {
    std::array<std::byte, kWrappingBytes> name{};
    for (std::size_t i = 0; i < name.size(); ++i) {
      name.at(i) = static_cast<std::byte>(round + i);
    }
    channel.Push(Numbered(round, name));
    const std::vector<Popped> popped = Drain(channel);
    ASSERT_EQ(popped.size(), 1U) << static_cast<int>(round);
    EXPECT_EQ(popped.at(0).name, std::vector<std::byte>(name.begin(), name.end()))
        << static_cast<int>(round);
  }
  EXPECT_EQ(channel.Losses().dropped, 0U);
}

TEST(RecordChannelTest, EachLossReasonHasItsOwnCounter) {
  RecordChannel channel(kLimited);
  const std::array<std::byte, kOverLimit> big{};
  channel.Push(Numbered(0, big));
  channel.CountDecodeFailure(Error::Win32(kErrorInvalidData, L"mock decode"));
  channel.CountDecodeFailure(Error::Win32(kErrorInvalidData, L"second"));
  try {
    throw std::runtime_error("mock throw");
  } catch (...) {
    channel.CountDecoderThrew();
  }
  const LossCounts losses = channel.Losses();
  EXPECT_EQ(losses.oversized, 1U);
  EXPECT_EQ(losses.decode_failed, 2U);
  EXPECT_EQ(losses.decoder_threw, 1U);
  EXPECT_EQ(losses.dropped, 0U);
  EXPECT_EQ(losses.gaps, 0U);
  const LossTexts texts = channel.Texts();
  EXPECT_NE(texts.decode_failed.value_or(L"").find(L"mock decode"), std::wstring::npos);
  EXPECT_NE(texts.decoder_threw.value_or(L"").find(L"mock throw"), std::wstring::npos);
  EXPECT_TRUE(Drain(channel).empty());
}

TEST(RecordChannelTest, AZeroLimitIsRefused) {
  EXPECT_THROW(RecordChannel({.records = 0, .bytes = 1, .max_record_bytes = 1}),
               std::invalid_argument);
}

// How much `make` adds to the process's physical memory: the median of several attempts, since the
// rest of the process can take or give back memory during one.
template <typename Make>
[[nodiscard]] std::size_t Added(const Make& make) {
  constexpr std::size_t kAttempts = 5;
  std::array<std::size_t, kAttempts> added{};
  for (std::size_t& bytes : added) {
    const std::size_t before = native::testing::WorkingSetBytes();
    const auto made = make();
    const std::size_t after = native::testing::WorkingSetBytes();
    bytes = after > before ? after - before : 0;
  }
  std::ranges::sort(added);
  return added.at(kAttempts / 2);
}

// The physical memory AddressSanitizer itself takes for `allocated` bytes: it keeps one shadow byte
// for 8, written at the allocation. 0 in other builds.
[[nodiscard]] constexpr std::size_t ShadowBytes([[maybe_unused]] std::size_t allocated) noexcept {
#if defined(__SANITIZE_ADDRESS__)
  constexpr std::size_t kBytesPerShadowByte = 8;
  return allocated / kBytesPerShadowByte;
#else
  return 0;
#endif
}

TEST(RecordChannelTest, AnIdleChannelTakesNoPhysicalMemory) {
  static constexpr ChannelLimits kLarge{
      .records = std::size_t{1} << 19U, .bytes = 64 * kMebibyte, .max_record_bytes = 1024};
  static constexpr std::size_t kReserved = (kLarge.records * sizeof(RawRecord)) + kLarge.bytes;
  const std::size_t untouched = Added([] {
    auto memory = std::make_unique<std::pmr::monotonic_buffer_resource>(kLarge.bytes);
    static_cast<void>(memory->allocate(1));
    return memory;
  });
  if (untouched > kLarge.bytes / 2) {
    GTEST_SKIP() << "this build's allocator writes to what it allocates";
  }
  constexpr std::size_t kLimit = (16 * kMebibyte) + ShadowBytes(kReserved);
  EXPECT_LT(Added([] { return std::make_unique<RecordChannel>(kLarge); }), kLimit);
  EXPECT_GT(Added([] { return std::vector<std::byte>(kReserved); }), kLimit)
      << "memory that is written shows";
}

}  // namespace
}  // namespace qi::capture
