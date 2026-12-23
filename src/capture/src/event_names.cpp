#include "event_names.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace qi::capture::detail {
namespace {

constexpr std::wstring_view kRegistryRoot = L"\\REGISTRY";

[[nodiscard]] constexpr wchar_t Upper(wchar_t c) noexcept {
  return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c;
}

[[nodiscard]] Name Share(std::wstring text) {
  return std::make_shared<const std::wstring>(std::move(text));
}

}  // namespace

EventNames::EventNames(const NameLimits& limits, const OpenObjects& open)
    : objects_(limits), file_keys_(limits), keys_(limits), blocks_(limits) {
  for (const OpenObject& file : open.files) {
    objects_.Set(file.object, Share(file.name), kBeforeCapture);
  }
  for (const OpenObject& key : open.keys) {
    keys_.Set(key.object, Share(key.name), kBeforeCapture);
  }
}

EventNames::Found EventNames::File(std::uint64_t object, std::uint64_t key, bool learn) {
  Found by_object = objects_.Find(object);
  Found by_key = file_keys_.Find(key);
  if (by_object.name) {
    // The name record of a key and the create of an object can each be the newer one.
    if (learn && key != 0 && (!by_key.name || by_key.time < by_object.time)) {
      file_keys_.Set(key, by_object.name, by_object.time);
    }
    return by_object;
  }
  if (learn && by_key.name) {
    objects_.Set(object, by_key.name, by_key.time);
  }
  return by_key;
}

void EventNames::SetFile(std::uint64_t object, std::uint64_t key, std::wstring path,
                         std::int64_t time) {
  const Name name = Share(std::move(path));
  objects_.Set(object, name, time);
  file_keys_.Set(key, name, time);
}

void EventNames::SetFileKey(std::uint64_t key, std::wstring path, std::int64_t time) {
  file_keys_.Set(key, Share(std::move(path)), time);
}

EventNames::Found EventNames::Key(std::uint64_t object) {
  Found found = keys_.Find(object);
  return found.name ? found : blocks_.Find(object);
}

void EventNames::SetKey(std::uint64_t object, std::wstring name, std::int64_t time) {
  keys_.Set(object, Share(std::move(name)), time);
}

void EventNames::SetControlBlock(std::uint64_t block, std::wstring name, std::int64_t time) {
  blocks_.Set(block, Share(std::move(name)), time);
}

std::wstring JoinKey(std::wstring_view base, std::wstring_view relative) {
  const bool whole =
      relative.size() >= kRegistryRoot.size() &&
      std::ranges::equal(relative.substr(0, kRegistryRoot.size()), kRegistryRoot, {}, Upper);
  if (base.empty() || whole) {
    return std::wstring(relative);
  }
  std::wstring name(base);
  if (!relative.empty()) {
    if (!name.ends_with(L'\\') && !relative.starts_with(L'\\')) {
      name += L'\\';
    }
    name += relative;
  }
  return name;
}

std::wstring TargetPath(std::wstring_view path, std::wstring_view target) {
  const std::size_t slash = path.find_last_of(L'\\');
  if (target.empty() || target.starts_with(L'\\') || slash == std::wstring_view::npos) {
    return std::wstring(target);
  }
  return std::wstring(path.substr(0, slash + 1)).append(target);
}

}  // namespace qi::capture::detail
