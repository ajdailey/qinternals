#pragma once

#include <compare>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {

// Looks up the schema of an event during its callback.
using LayoutLookup = std::function<Result<native::EtwLayout>(const native::EtwEvent& event)>;

// Event layouts keyed by provider, event id, version and opcode (classic kernel events share id 0).
// A key's first event is answered by ClassicLayout, else by the lookup; the answer is kept, a
// failure too. Thread-safe; the lookup runs outside the lock, so two threads can look one key up at
// once and the first answer stays.
class SchemaCache {
 public:
  // `lookup` is native::QueryEventLayout outside tests. It can block for seconds for a classic
  // event.
  explicit SchemaCache(LayoutLookup lookup);

  // The layout of `event`'s key. Call it during the event's callback.
  [[nodiscard]] Result<std::shared_ptr<const native::EtwLayout>> Find(
      const native::EtwEvent& event);

 private:
  struct Key {
    native::Guid provider;
    std::uint16_t id = 0;
    std::uint8_t version = 0;
    std::uint8_t opcode = 0;

    friend auto operator<=>(const Key&, const Key&) = default;
  };

  LayoutLookup lookup_;
  std::mutex mutex_;  // Guards entries_; held for no call.
  std::map<Key, Result<std::shared_ptr<const native::EtwLayout>>> entries_;
};

}  // namespace qi::etw
