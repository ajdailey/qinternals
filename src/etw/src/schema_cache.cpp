#include "qi/etw/schema_cache.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_layouts.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {

SchemaCache::SchemaCache(LayoutLookup lookup) : lookup_(std::move(lookup)) {}

SchemaCache::Key SchemaCache::KeyOf(const native::EtwEvent& event) noexcept {
  return {.provider = event.provider,
          .id = event.id,
          .version = event.version,
          .opcode = event.id == 0 ? event.opcode : std::uint8_t{0},
          .own_schema = event.own_schema};
}

const SchemaCache::Layout* SchemaCache::Kept(const Key& key) const {
  const auto found = entries_.find(key);
  return found != entries_.end() ? &found->second : nullptr;
}

SchemaCache::Layout SchemaCache::Ask(const native::EtwEvent& event) const {
  std::optional<native::EtwLayout> built_in = ClassicLayout(event);
  Result<native::EtwLayout> layout =
      built_in ? Result<native::EtwLayout>(*std::move(built_in)) : lookup_(event);
  return layout ? Layout(std::make_shared<const native::EtwLayout>(*std::move(layout)))
                : std::unexpected(layout.error());
}

Result<std::shared_ptr<const native::EtwLayout>> SchemaCache::Find(const native::EtwEvent& event) {
  const Key key = KeyOf(event);
  {
    const std::scoped_lock lock(mutex_);
    if (const Layout* kept = Kept(key)) {
      return *kept;
    }
  }
  Layout answer = Ask(event);
  const std::scoped_lock lock(mutex_);
  return entries_.try_emplace(key, std::move(answer)).first->second;
}

Result<std::shared_ptr<const native::EtwLayout>> SchemaCache::FindOther(
    const native::EtwEvent& event) {
  const Key key = KeyOf(event);
  bool late = false;
  {
    const std::scoped_lock lock(mutex_);
    if (const Layout* kept = Kept(key)) {
      return *kept;
    }
    late = others_ >= kMostOthers;
    if (late && ++late_ % kLateShare != 0) {
      constexpr std::uint32_t kErrorNotEnoughQuota = 1816;  // ERROR_NOT_ENOUGH_QUOTA
      return std::unexpected(
          Error::Win32(kErrorNotEnoughQuota,
                       std::format(L"schema of event {}, version {}: too many other events",
                                   event.id, event.version)));
    }
  }
  Layout answer = Ask(event);
  // A manifest has a schema for few keys.
  if (late && (!answer || event.own_schema || event.id == 0)) {
    return answer;
  }
  const std::scoped_lock lock(mutex_);
  const auto [kept, added] = entries_.try_emplace(key, std::move(answer));
  others_ += added && !late ? 1U : 0U;
  return kept->second;
}

}  // namespace qi::etw
