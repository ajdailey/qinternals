// The match id and return addresses of an event's stack trace item, and the bytes of the filter
// that asks for the stacks of some events only.

#include "etw_stack.h"

#include <gtest/gtest.h>
#include <windows.h>
// evntcons.h needs windows.h first.
#include <evntcons.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qi/native/etw_calls.h"

namespace qi::native::detail {
namespace {

constexpr std::uint64_t kKernel = 0xFFFF'F800'0000'1000;
constexpr std::uint64_t kUser = 0x7FF6'0000'1000;
constexpr std::uint32_t kUser32 = 0x7700'1000;
constexpr std::uint64_t kMatchId = 0x1122'3344'5566'7788;

using Addresses = std::vector<std::uint64_t>;

// An event record with extended data items.
class Items {
 public:
  template <typename Address>
  Items& Add(const std::vector<Address>& addresses) {
    std::vector<std::byte> data;
    Append(data, std::as_bytes(std::span(&kMatchId, 1)));
    Append(data, std::as_bytes(std::span(addresses)));
    return Item(sizeof(Address) == sizeof(std::uint64_t) ? EVENT_HEADER_EXT_TYPE_STACK_TRACE64
                                                         : EVENT_HEADER_EXT_TYPE_STACK_TRACE32,
                std::move(data));
  }
  Items& Item(USHORT type, std::vector<std::byte> data) {
    data_.push_back(std::move(data));
    EVENT_HEADER_EXTENDED_DATA_ITEM item{};
    item.ExtType = type;
    item.DataSize = static_cast<USHORT>(data_.back().size());
    item.DataPtr = std::bit_cast<std::uintptr_t>(data_.back().data());
    items_.push_back(item);
    return *this;
  }
  // The last item says `size` bytes.
  Items& Cut(USHORT size) {
    items_.back().DataSize = size;
    return *this;
  }

  struct Read {
    std::uint64_t match = 0;
    Addresses addresses{};
    friend bool operator==(const Read&, const Read&) = default;
  };
  [[nodiscard]] EVENT_RECORD Record() {
    EVENT_RECORD record{};
    record.ExtendedData = items_.data();
    record.ExtendedDataCount = static_cast<USHORT>(items_.size());
    return record;
  }
  [[nodiscard]] Read Stack() {
    EtwStackBuffer buffer{};
    const EtwStack stack = ReadStack(Record(), buffer);
    return {.match = stack.match, .addresses = {stack.addresses.begin(), stack.addresses.end()}};
  }

 private:
  static void Append(std::vector<std::byte>& to, std::span<const std::byte> bytes) {
    to.insert(to.end(), bytes.begin(), bytes.end());
  }

  std::vector<std::vector<std::byte>> data_;
  std::vector<EVENT_HEADER_EXTENDED_DATA_ITEM> items_;
};

TEST(EtwStackTest, AnItemGivesItsMatchIdAndAddresses) {
  EXPECT_EQ(Items().Add(Addresses{kKernel, kKernel + 1}).Stack(),
            (Items::Read{.match = kMatchId, .addresses = {kKernel, kKernel + 1}}));
}

TEST(EtwStackTest, A32BitItemIsWidened) {
  const std::vector<std::uint32_t> user{kUser32, kUser32 + 1};
  EXPECT_EQ(Items().Add(user).Stack(),
            (Items::Read{.match = kMatchId, .addresses = {kUser32, kUser32 + 1}}));
}

TEST(EtwStackTest, AnItemOfAnotherTypeIsNoStack) {
  constexpr std::size_t kBytes = 32;
  EXPECT_EQ(Items()
                .Item(EVENT_HEADER_EXT_TYPE_SID, std::vector<std::byte>(kBytes))
                .Add(Addresses{kUser})
                .Stack(),
            (Items::Read{.match = kMatchId, .addresses = {kUser}}));
  EXPECT_EQ(Items().Item(EVENT_HEADER_EXT_TYPE_SID, std::vector<std::byte>(kBytes)).Stack(),
            Items::Read{});
  EXPECT_EQ(Items().Stack(), Items::Read{});
  EVENT_RECORD bare{};
  bare.ExtendedDataCount = 1;
  EtwStackBuffer buffer{};
  EXPECT_TRUE(ReadStack(bare, buffer).addresses.empty()) << "no items behind the count";
}

TEST(EtwStackTest, ASchemaItemIsFoundBehindAnother) {
  constexpr std::size_t kBytes = 32;
  Items items;
  EXPECT_FALSE(HasOwnSchema(items.Record()));
  items.Add(Addresses{kUser});
  EXPECT_FALSE(HasOwnSchema(items.Record()));
  items.Item(EVENT_HEADER_EXT_TYPE_EVENT_SCHEMA_TL, std::vector<std::byte>(kBytes));
  EXPECT_TRUE(HasOwnSchema(items.Record()));
  EVENT_RECORD bare{};
  bare.ExtendedDataCount = 1;
  EXPECT_FALSE(HasOwnSchema(bare)) << "no items behind the count";
}

TEST(EtwStackTest, ACutItemGivesItsWholeAddresses) {
  constexpr USHORT kInsideMatchId = 7;
  constexpr USHORT kInsideSecondAddress = 8 + 8 + 7;
  EXPECT_EQ(Items().Add(Addresses{kKernel}).Cut(kInsideMatchId).Stack(), Items::Read{});
  EXPECT_EQ(Items().Add(Addresses{kKernel, kKernel + 1}).Cut(kInsideSecondAddress).Stack(),
            (Items::Read{.match = kMatchId, .addresses = {kKernel}}));
}

TEST(EtwStackTest, AStackPastTheBoundIsCut) {
  const Addresses longer(kMaxEtwStackFrames + 1, kUser);
  EXPECT_EQ(Items().Add(longer).Stack(),
            (Items::Read{.match = kMatchId, .addresses = Addresses(kMaxEtwStackFrames, kUser)}));
}

TEST(EtwStackTest, TheFilterLetsInItsIdsOnly) {
  constexpr std::array<std::uint16_t, 2> kIds{0x0C, 0x0102};
  const std::vector<std::byte> expected{std::byte{1},    std::byte{0},  // FilterIn, reserved.
                                        std::byte{2},    std::byte{0},  // Two ids.
                                        std::byte{0x0C}, std::byte{0},
                                        std::byte{0x02}, std::byte{0x01}};
  EXPECT_EQ(StackFilter(kIds), expected);
}

}  // namespace
}  // namespace qi::native::detail
