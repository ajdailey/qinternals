#include "open_key_names.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/capture/record_channel.h"
#include "registry_records.h"

namespace qi::capture::detail {
namespace {

constexpr std::wstring_view kGap = L"events were dropped after the read";

// The entry of `object` in `keys`, which are by object; null without one.
[[nodiscard]] OpenObject* Find(std::vector<OpenObject>& keys, std::uint64_t object) {
  const auto found = std::ranges::lower_bound(keys, object, {}, &OpenObject::object);
  return found != keys.end() && found->object == object ? &*found : nullptr;
}

}  // namespace

void OpenKeyNames::Arrived(Channel channel, const RawRecord& record) noexcept {
  if (awaited_ && channel == Channel::kManifest) {
    newest_manifest_ = std::max(newest_manifest_, record.time);
  }
  if (awaited_ && record.source == Source::kRegistry) {
    first_registry_ = std::min(first_registry_, record.time);
  }
}

void OpenKeyNames::Before(std::int64_t time, EventNames& names) {
  if (time > read_time_ && !at_read_.empty()) {
    for (OpenObject& key : std::exchange(at_read_, {})) {
      names.SetKey(key.object, std::move(key.name), read_time_);
    }
  }
}

void OpenKeyNames::Give(OpenObject key, EventNames& names) {
  const EventNames::Found opened = names.Key(key.object);
  if (!key.name.empty() && opened.name && *opened.name != key.name && IsWholeKey(*opened.name)) {
    at_read_.push_back(std::move(key));
  } else {
    names.SetKey(key.object, std::move(key.name), read_time_);
  }
}

void OpenKeyNames::Taken(const RawRecord& record, const MergeOrder& order, EventNames& names) {
  if (awaited_ && ChangesKey(record)) {
    if (early_.size() < kMostEarly) {
      early_.push_back({.object = record.object, .time = record.time});
    } else {
      early_cut_ = true;
    }
  }
  if (awaited_ && order.channel == Channel::kManifest && record.dropped_before != 0) {
    early_marker_ = std::max(early_marker_, record.time);
  }
  if (pending_.empty()) {
    return;
  }
  for (; !pending_.empty() && pending_.back().after <= order; pending_.pop_back()) {
    Give(std::move(pending_.back().key), names);
  }
  if (pending_.empty()) {
    pending_ = {};
  }
}

void OpenKeyNames::Set(OpenKeys keys) {
  end_ = keys.end;
  if (awaited_) {
    read_time_ = keys.time;
    keys_ = std::move(keys);
  }
}

std::wstring_view OpenKeyNames::NoneFor(std::wstring_view missing) const noexcept {
  constexpr std::wstring_view kNoneRead = L"the read gave none";
  if (keys_ && keys_->keys.empty()) {
    return kNoneRead;
  }
  if (!missing.empty()) {
    return missing;
  }
  if (!keys_) {
    return kNoneRead;
  }
  if (early_cut_) {
    return L"too many keys were opened and closed during the read";
  }
  // One from before the read shows that the provider ran by then: the changes since the read have
  // records.
  if (first_registry_ > read_time_) {
    return L"no registry event is as old as the read";
  }
  return early_marker_ > read_time_ ? kGap : std::wstring_view();
}

SettledKeys OpenKeyNames::Settle(std::wstring_view missing, const ReorderWindow& held,
                                 EventNames& names) {
  awaited_ = false;
  SettledKeys settled{.read = keys_ ? keys_->keys.size() : 0,
                      .named = 0,
                      .refused = keys_ ? keys_->refused : 0,
                      .none_for = NoneFor(missing)};
  const std::vector<Early> early = std::exchange(early_, {});
  std::optional<OpenKeys> read = std::exchange(keys_, std::nullopt);
  if (!read || !settled.none_for.empty()) {
    return settled;
  }
  std::vector<OpenObject>& keys = read->keys;
  for (const Early& change : early) {
    if (OpenObject* key = change.time > read_time_ ? Find(keys, change.object) : nullptr) {
      // An empty name is none.
      key->name.clear();
    }
  }
  // A marker does not tell when the records before it were lost: every name waits for the last one,
  // and none is certain with one after the read.
  std::optional<MergeOrder> marker;
  std::vector<std::optional<MergeOrder>> changed(keys.size());
  held.ForEach(Channel::kManifest, [&](const HeldRecord& one) {
    if (one.record.dropped_before != 0) {
      marker = std::max(marker, std::optional(one.Order()));
    }
    if (one.record.time <= read_time_ && ChangesKey(one.record)) {
      if (const OpenObject* key = Find(keys, one.record.object)) {
        std::optional<MergeOrder>& last = changed.at(static_cast<std::size_t>(key - keys.data()));
        last = std::max(last, std::optional(one.Order()));
      }
    }
  });
  if (marker && marker->time > read_time_) {
    settled.none_for = kGap;
    return settled;
  }
  for (std::size_t i = 0; i < changed.size(); ++i) {
    OpenObject& key = keys.at(i);
    settled.named += key.name.empty() ? 0U : 1U;
    const std::optional<MergeOrder> after = std::max(marker, changed.at(i));
    if (after) {
      pending_.push_back({.after = *after, .key = std::move(key)});
    } else {
      Give(std::move(key), names);
    }
  }
  std::ranges::sort(pending_, std::ranges::greater{}, &Pending::after);
  return settled;
}

bool OpenKeyNames::OwnRead(const RawRecord& record) const noexcept {
  return record.source == Source::kRegistry && reader_.tid != 0 && record.tid == reader_.tid &&
         record.pid == reader_.pid && record.time <= end_;
}

std::size_t OpenKeyNames::RetainedBytes() const noexcept {
  const auto text = [](const OpenObject& key) { return key.name.capacity() * sizeof(wchar_t); };
  std::size_t bytes = (early_.capacity() * sizeof(Early)) + (pending_.capacity() * sizeof(Pending));
  for (const Pending& pending : pending_) {
    bytes += text(pending.key);
  }
  bytes += at_read_.capacity() * sizeof(OpenObject);
  for (const OpenObject& key : at_read_) {
    bytes += text(key);
  }
  if (keys_) {
    bytes += keys_->keys.capacity() * sizeof(OpenObject);
    for (const OpenObject& key : keys_->keys) {
      bytes += text(key);
    }
  }
  return bytes;
}

}  // namespace qi::capture::detail
