#include "qi/etw/schema_cache.h"

#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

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

}  // namespace qi::etw
