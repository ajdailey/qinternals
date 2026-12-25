// The built-in classic layouts: the kinds they cover and no other, and the field offsets for both
// pointer sizes.

#include "qi/etw/classic_layouts.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/payload_reader.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::size_t kKinds = 40;
constexpr std::size_t kPayloadBytes = 128;

[[nodiscard]] native::EtwEvent EventOf(const ClassicLayoutKey& key) {
  native::EtwEvent event;
  event.provider = key.provider;
  event.version = key.version;
  event.opcode = key.opcode;
  return event;
}

TEST(ClassicLayoutsTest, EachKindHasALayoutAndNoOtherVersionIdOrProviderDoes) {
  std::vector<ClassicLayoutKey> keys = ClassicLayoutKeys();
  EXPECT_EQ(keys.size(), kKinds);
  std::ranges::sort(keys);
  EXPECT_EQ(std::ranges::adjacent_find(keys), keys.end()) << "one kind twice";
  for (const ClassicLayoutKey& key : keys) {
    native::EtwEvent event = EventOf(key);
    const std::optional<native::EtwLayout> layout = ClassicLayout(event);
    EXPECT_TRUE(layout && !layout->fields.empty()) << int{key.opcode};
    event.version = static_cast<std::uint8_t>(key.version + 1);
    EXPECT_FALSE(ClassicLayout(event).has_value()) << int{key.opcode};
    event = EventOf(key);
    event.id = 1;
    EXPECT_FALSE(ClassicLayout(event).has_value()) << int{key.opcode};
    event = EventOf(key);
    event.provider = kImageClass;
    EXPECT_FALSE(ClassicLayout(event).has_value()) << int{key.opcode};
  }
  EXPECT_FALSE(ClassicLayout(EventOf({.provider = kFileIoClass, .version = 3, .opcode = 76})));
}

struct Placed {
  ClassicLayoutKey key;
  std::wstring_view field;
  std::size_t offset64 = 0;
  std::size_t offset32 = 0;
};

// Of a payload of zeros: a string is its terminator, the SID two pointers and 8 bytes.
TEST(ClassicLayoutsTest, PointersTakeTheEventsPointerSize) {
  constexpr std::uint8_t kRead = 67;
  constexpr std::uint8_t kSetInfo = 69;
  constexpr std::uint8_t kEnumerate = 72;
  const auto file = [](std::uint8_t opcode, std::uint8_t version = 3) {
    return ClassicLayoutKey{.provider = kFileIoClass, .version = version, .opcode = opcode};
  };
  const ClassicLayoutKey kcb{
      .provider = kRegistryClass, .version = 2, .opcode = registry_op::kKcbCreate};
  const ClassicLayoutKey process{
      .provider = kProcessClass, .version = 4, .opcode = process_op::kStart};
  const std::vector<Placed> placed{
      {.key = file(file_io::kName, 2), .field = L"FileName", .offset64 = 8, .offset32 = 4},
      {.key = file(file_io::kCreate), .field = L"OpenPath", .offset64 = 32, .offset32 = 24},
      {.key = file(file_io::kFirstOperation), .field = L"TTID", .offset64 = 24, .offset32 = 12},
      {.key = file(kRead), .field = L"IoFlags", .offset64 = 40, .offset32 = 28},
      {.key = file(kSetInfo), .field = L"InfoClass", .offset64 = 36, .offset32 = 20},
      {.key = file(kEnumerate), .field = L"FileName", .offset64 = 40, .offset32 = 28},
      {.key = file(file_io::kFilterPreOperation),
       .field = L"MajorFunction",
       .offset64 = 40,
       .offset32 = 20},
      {.key = kcb, .field = L"KeyName", .offset64 = 24, .offset32 = 20},
      {.key = process, .field = L"UserSID", .offset64 = 36, .offset32 = 28},
      {.key = process, .field = L"ImageFileName", .offset64 = 60, .offset32 = 44},
      {.key = process, .field = L"CommandLine", .offset64 = 61, .offset32 = 45},
      {.key = process, .field = L"ApplicationId", .offset64 = 65, .offset32 = 49},
  };
  const std::array<std::byte, kPayloadBytes> zeros{};
  for (const Placed& expected : placed) {
    const std::optional<native::EtwLayout> layout = ClassicLayout(EventOf(expected.key));
    ASSERT_TRUE(layout.has_value());
    for (const auto& [pointer_size, offset] :
         {std::pair(sizeof(std::uint64_t), expected.offset64),
          std::pair(sizeof(std::uint32_t), expected.offset32)}) {
      const PayloadReader reader(*layout, zeros, pointer_size);
      const Result<FieldExtent> extent = reader.Extent(expected.field);
      ASSERT_TRUE(extent.has_value()) << extent.error().ToString();
      EXPECT_EQ(extent->offset, offset)
          << "opcode " << int{expected.key.opcode} << " pointers of " << pointer_size;
    }
  }
}

}  // namespace
}  // namespace qi::etw
