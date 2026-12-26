// SchemaCache over a counting lookup: one lookup per key, none for a built-in layout, a failure
// kept like a layout, and the limits of the events no caller reads.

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
  const auto same = cache.Find(event);
  ASSERT_TRUE(same.has_value());
  EXPECT_EQ(*same, *next) << "a manifest's schema does not depend on the opcode";
  event.id = kOtherId;
  EXPECT_TRUE(cache.Find(event).has_value());
  event.provider.data1 = 1;
  EXPECT_TRUE(cache.Find(event).has_value());
  EXPECT_EQ(lookups, 4);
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

// The layout of an event with its own schema is not the manifest's of the same id.
TEST(SchemaCacheTest, AnEventWithItsOwnSchemaHasItsOwnKey) {
  SchemaCache cache([](const native::EtwEvent& event) {
    native::EtwLayout layout;
    layout.fields.push_back({.name = event.own_schema ? L"own" : L"manifest"});
    return Result<native::EtwLayout>(layout);
  });
  native::EtwEvent event;
  event.id = kEventId;
  event.own_schema = true;
  const auto own = cache.Find(event);
  ASSERT_TRUE(own.has_value());
  EXPECT_EQ((*own)->fields.at(0).name, L"own");
  event.own_schema = false;
  const auto manifest = cache.Find(event);
  ASSERT_TRUE(manifest.has_value());
  EXPECT_EQ((*manifest)->fields.at(0).name, L"manifest");
}

class SchemaCacheLimitTest : public ::testing::Test {
 protected:
  static constexpr std::uint16_t kReal = 0xFFFF;  // The one id the manifest has.

  // Fills the limit with events the manifest does not have.
  void SetUp() override {
    for (std::size_t i = 0; i < SchemaCache::kMostOthers; ++i) {
      ASSERT_EQ(Other(static_cast<std::uint16_t>(i + 1)), kErrorNotFound);
    }
    ASSERT_EQ(lookups_, SchemaCache::kMostOthers);
  }

  // The error of an event no caller reads, 0 for a layout.
  [[nodiscard]] std::uint32_t Other(std::uint16_t id) {
    native::EtwEvent event;
    event.id = id;
    const auto found = cache_.FindOther(event);
    return found ? 0 : found.error().code();
  }
  [[nodiscard]] SchemaCache& cache() noexcept { return cache_; }
  [[nodiscard]] std::size_t lookups() const noexcept { return lookups_; }

 private:
  std::size_t lookups_ = 0;
  SchemaCache cache_{[this](const native::EtwEvent& event) -> Result<native::EtwLayout> {
    ++lookups_;
    if (event.id != kReal && event.provider.data1 == 0) {
      return std::unexpected(Error::Win32(kErrorNotFound, L"TdhGetEventInformation"));
    }
    return native::EtwLayout();
  }};
};

TEST_F(SchemaCacheLimitTest, AnEventTheCallerReadsIsAnsweredWhateverCameBefore) {
  native::EtwEvent event;
  event.id = kEventId;
  event.provider.data1 = 1;
  EXPECT_TRUE(cache().Find(event).has_value());
  for (const ClassicLayoutKey& key : ClassicLayoutKeys()) {
    native::EtwEvent classic;
    classic.provider = key.provider;
    classic.version = key.version;
    classic.opcode = key.opcode;
    EXPECT_TRUE(cache().Find(classic).has_value());
  }
  EXPECT_EQ(Other(1), kErrorNotFound) << "a kept answer";
}

TEST_F(SchemaCacheLimitTest, OtherEventsPastTheLimitAreLookedUpNowAndThen) {
  constexpr std::size_t kEvents = 10 * SchemaCache::kLateShare;
  constexpr auto kFirst = static_cast<std::uint16_t>(SchemaCache::kMostOthers + 1);
  std::size_t refused = 0;
  for (std::size_t i = 0; i < kEvents; ++i) {
    refused += Other(static_cast<std::uint16_t>(kFirst + i)) == kErrorNotEnoughQuota ? 1U : 0U;
  }
  EXPECT_EQ(refused, kEvents - (kEvents / SchemaCache::kLateShare));
  EXPECT_EQ(lookups(), SchemaCache::kMostOthers + (kEvents / SchemaCache::kLateShare));
  // A real one has its layout within the share, and keeps it.
  std::size_t events = 1;
  for (; Other(kReal) != 0 && events < kEvents; ++events) {
  }
  EXPECT_LE(events, SchemaCache::kLateShare);
  const std::size_t until = lookups();
  EXPECT_EQ(Other(kReal), 0U);
  EXPECT_EQ(lookups(), until);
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
