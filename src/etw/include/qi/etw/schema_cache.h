#pragma once

#include <compare>
#include <cstddef>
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

// Event layouts keyed by provider, event id, version and, for the classic events, which share id 0,
// opcode: a manifest's schema does not depend on it. An event that brings its own schema has a key
// apart, so it never gives the layout of a manifest's event. A key's first event is answered by
// ClassicLayout, else by the lookup; the answer is kept, a failure too. Thread-safe; the lookup
// runs outside the lock, so two threads can look one key up at once and the first answer stays.
class SchemaCache {
 public:
  // The keys FindOther looks up and keeps, whatever the answer. A session's providers have some 100
  // events, few of them of an id no caller reads.
  static constexpr std::size_t kMostOthers = 1024;
  // Past that, one of so many of its events with a new key is looked up, and a manifest's layout
  // kept: a real event of a late id has its layout soon, and invented ids cost few lookups.
  static constexpr std::size_t kLateShare = 64;

  // `lookup` is native::QueryEventLayout outside tests. It can block for seconds for a classic
  // event.
  explicit SchemaCache(LayoutLookup lookup);

  // The layout of `event`'s key. Call it during the event's callback, and for an event whose id
  // (classic: opcode) the caller reads only: those keys are few and have no limit, so no other
  // event can take their place.
  [[nodiscard]] Result<std::shared_ptr<const native::EtwLayout>> Find(
      const native::EtwEvent& event);
  // The same for an event of any other id, within the limits: past them a key fails with
  // ERROR_NOT_ENOUGH_QUOTA.
  [[nodiscard]] Result<std::shared_ptr<const native::EtwLayout>> FindOther(
      const native::EtwEvent& event);

 private:
  using Layout = Result<std::shared_ptr<const native::EtwLayout>>;
  struct Key {
    native::Guid provider;
    std::uint16_t id = 0;
    std::uint8_t version = 0;
    std::uint8_t opcode = 0;
    bool own_schema = false;

    friend auto operator<=>(const Key&, const Key&) = default;
  };

  [[nodiscard]] static Key KeyOf(const native::EtwEvent& event) noexcept;
  // The kept answer for `key`, or null, with mutex_ held.
  [[nodiscard]] const Layout* Kept(const Key& key) const;
  // The answer for `event` from ClassicLayout or the lookup, without mutex_.
  [[nodiscard]] Layout Ask(const native::EtwEvent& event) const;

  LayoutLookup lookup_;
  std::mutex mutex_;  // Guards the members below; held for no call.
  std::map<Key, Layout> entries_;
  std::size_t others_ = 0;  // The entries FindOther added within its limit,
  std::size_t late_ = 0;    // and its events with a new key past it.
};

}  // namespace qi::etw
