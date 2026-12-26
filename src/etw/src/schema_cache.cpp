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

Result<std::shared_ptr<const native::EtwLayout>> SchemaCache::Find(const native::EtwEvent& event) {
  const Key key{
      .provider = event.provider, .id = event.id, .version = event.version, .opcode = event.opcode};
  {
    const std::scoped_lock lock(mutex_);
    if (const auto found = entries_.find(key); found != entries_.end()) {
      return found->second;
    }
    if (Full(key)) {
      constexpr std::uint32_t kErrorNotEnoughQuota = 1816;  // ERROR_NOT_ENOUGH_QUOTA
      return std::unexpected(Error::Win32(
          kErrorNotEnoughQuota, std::format(L"schema of event {}, version {}, opcode {}: too many",
                                            event.id, event.version, event.opcode)));
    }
  }
  std::optional<native::EtwLayout> built_in = ClassicLayout(event);
  Result<native::EtwLayout> layout =
      built_in ? Result<native::EtwLayout>(*std::move(built_in)) : lookup_(event);
  Result<std::shared_ptr<const native::EtwLayout>> entry =
      layout ? Result<std::shared_ptr<const native::EtwLayout>>(
                   std::make_shared<const native::EtwLayout>(*std::move(layout)))
             : std::unexpected(layout.error());
  const std::scoped_lock lock(mutex_);
  return entries_.try_emplace(key, std::move(entry)).first->second;
}

bool SchemaCache::Full(const Key& key) const {
  const auto first = entries_.lower_bound(Key{.provider = key.provider, .id = key.id});
  std::size_t of_id = 0;
  for (auto entry = first; entry != entries_.end() && entry->first.provider == key.provider &&
                           entry->first.id == key.id;
       ++entry) {
    ++of_id;
  }
  return entries_.size() >= kMostKeys || of_id >= kMostOfOneId;
}

}  // namespace qi::etw
