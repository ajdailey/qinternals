// SchemaCache over a counting lookup: one lookup per provider, id, version and opcode, none for a
// built-in layout, a failure kept like a layout.

#include "qi/etw/schema_cache.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/classic_layouts.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorNotFound = 1168;  // ERROR_NOT_FOUND: TDH has no schema.
constexpr std::uint32_t kErrorNotEnoughQuota = 1816;
constexpr std::uint16_t kEventId = 10;
constexpr std::uint16_t kOtherId = 11;

TEST(SchemaCacheTest, EachKeyIsLookedUpOnce) {
  int lookups = 0;
  SchemaCache cache([&lookups](const native::EtwEvent& event) {
    ++lookups;
    native::EtwLayout layout;
    layout.fields.push_back({.name = event.version == 0 ? L"v0" : L"v1"});
    return Result<native::EtwLayout>(layout);
  });
  native::EtwEvent event;
  event.id = kEventId;
  const auto first = cache.Find(event);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ((*first)->fields.at(0).name, L"v0");
  const auto again = cache.Find(event);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(*again, *first);
  EXPECT_EQ(lookups, 1);

  event.version = 1;
  const auto next = cache.Find(event);
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ((*next)->fields.at(0).name, L"v1");
  event.opcode = 1;
  EXPECT_TRUE(cache.Find(event).has_value());
  event.id = kOtherId;
  EXPECT_TRUE(cache.Find(event).has_value());
  event.provider.data1 = 1;
  EXPECT_TRUE(cache.Find(event).has_value());
  EXPECT_EQ(lookups, 5);
}

TEST(SchemaCacheTest, ABuiltInLayoutNeedsNoLookupAndAnotherVersionNeedsOne) {
  constexpr std::uint8_t kLaterVersion = 0xEE;
  int lookups = 0;
  SchemaCache cache([&lookups](const native::EtwEvent& /*event*/) {
    ++lookups;
    native::EtwLayout layout;
    layout.fields.push_back({.name = L"looked up"});
    return Result<native::EtwLayout>(layout);
  });
  for (const ClassicLayoutKey& key : ClassicLayoutKeys()) {
    native::EtwEvent event;
    event.provider = key.provider;
    event.version = key.version;
    event.opcode = key.opcode;
    const auto found = cache.Find(event);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(**found, ClassicLayout(event));
  }
  EXPECT_EQ(lookups, 0);
  native::EtwEvent later;
  later.provider = kProcessClass;
  later.version = kLaterVersion;
  later.opcode = process_op::kStart;
  for (int event = 0; event < 2; ++event) {
    const auto found = cache.Find(later);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ((*found)->fields.at(0).name, L"looked up");
  }
  EXPECT_EQ(lookups, 1);
}

// Past the limit of one id nothing is looked up; the known keys and other ids still answer.
TEST(SchemaCacheTest, OneEventsVersionsAreLimited) {
  constexpr unsigned kOpcodeValues = 256;
  std::size_t lookups = 0;
  SchemaCache cache([&lookups](const native::EtwEvent& /*event*/) {
    ++lookups;
    return Result<native::EtwLayout>(native::EtwLayout());
  });
  native::EtwEvent event;
  event.id = kEventId;
  for (unsigned i = 0; i < SchemaCache::kMostOfOneId; ++i) {
    event.version = static_cast<std::uint8_t>(i / kOpcodeValues);
    event.opcode = static_cast<std::uint8_t>(i % kOpcodeValues);
    ASSERT_TRUE(cache.Find(event).has_value());
  }
  ++event.version;
  const auto past = cache.Find(event);
  ASSERT_FALSE(past.has_value());
  EXPECT_EQ(past.error().code(), kErrorNotEnoughQuota);
  EXPECT_EQ(lookups, SchemaCache::kMostOfOneId);
  --event.version;
  EXPECT_TRUE(cache.Find(event).has_value());
  EXPECT_EQ(lookups, SchemaCache::kMostOfOneId);
  event.id = kOtherId;
  EXPECT_TRUE(cache.Find(event).has_value());
}

TEST(SchemaCacheTest, AllKeysAreLimited) {
  std::size_t lookups = 0;
  SchemaCache cache([&lookups](const native::EtwEvent& /*event*/) {
    ++lookups;
    return Result<native::EtwLayout>(native::EtwLayout());
  });
  native::EtwEvent event;
  for (std::size_t i = 0; i < SchemaCache::kMostKeys; ++i) {
    event.id = static_cast<std::uint16_t>(i);
    ASSERT_TRUE(cache.Find(event).has_value());
  }
  ++event.id;
  EXPECT_FALSE(cache.Find(event).has_value());
  EXPECT_EQ(lookups, SchemaCache::kMostKeys);
}

TEST(SchemaCacheTest, AFailureIsKept) {
  int lookups = 0;
  SchemaCache cache([&lookups](const native::EtwEvent& /*event*/) {
    ++lookups;
    return Result<native::EtwLayout>(
        std::unexpected(Error::Win32(kErrorNotFound, L"TdhGetEventInformation")));
  });
  const native::EtwEvent event;
  for (int i = 0; i < 2; ++i) {
    const auto found = cache.Find(event);
    ASSERT_FALSE(found.has_value());
    EXPECT_EQ(found.error().code(), kErrorNotFound);
  }
  EXPECT_EQ(lookups, 1);
}

}  // namespace
}  // namespace qi::etw
