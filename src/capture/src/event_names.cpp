#include "event_names.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/native/text.h"

namespace qi::capture::detail {
namespace {

constexpr std::wstring_view kRegistryRoot = L"\\REGISTRY";

[[nodiscard]] constexpr wchar_t Upper(wchar_t c) noexcept {
  return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c;
}

[[nodiscard]] Name Share(std::wstring text) {
  return std::make_shared<const std::wstring>(std::move(text));
}

[[nodiscard]] std::wstring_view LastPart(std::wstring_view path) {
  const std::size_t slash = path.find_last_of(L'\\');
  return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
}

}  // namespace

EventNames::EventNames(const NameLimits& limits, const OpenObjects& open)
    : objects_(limits), file_keys_(limits), keys_(limits), blocks_(limits) {
  for (const OpenObject& file : open.files) {
    objects_.Set(file.object, Share(file.name), kBeforeCapture);
  }
}

EventNames::Found EventNames::File(std::uint64_t object, std::uint64_t key, bool learn) {
  const Found by_key = file_keys_.Find(key);
  const Found known = objects_.Find(object);
  Found found = known.name ? renames_.After(key, known) : known;
  const bool reused = found.name && found.time == kBeforeCapture && by_key.name &&
                      !native::EqualsIgnoringCase(LastPart(*found.name), LastPart(*by_key.name));
  if (!found.name || reused) {
    found = by_key;
  }
  if (!learn) {
    return found;
  }
  if (!found.name) {
    objects_.Erase(object, known.time);
    return found;
  }
  if (!known.name || found.time != known.time) {
    objects_.Set(object, found.name, found.time);
  }
  // The name record of a key and the create of an object can each be the newer one.
  if (!by_key.name || by_key.time < found.time) {
    file_keys_.Set(key, found.name, found.time);
  }
  return found;
}

void EventNames::SetFile(std::uint64_t object, std::uint64_t key, std::wstring path,
                         std::int64_t time) {
  if (path.empty()) {
    objects_.Erase(object, time);
    return;
  }
  const Name name = Share(std::move(path));
  objects_.Set(object, name, time);
  file_keys_.Set(key, name, time);
}

void EventNames::RenameFile(const FileRename& rename) {
  if (rename.to) {
    objects_.Set(rename.object, rename.to, rename.time);
    file_keys_.Set(rename.key, rename.to, rename.time);
  } else {
    objects_.Erase(rename.object, rename.time);
    file_keys_.Erase(rename.key, rename.time);
  }
  renames_.Add(rename);
  unconfirmed_.Erase(rename.key);
}

void EventNames::SetFileKey(std::uint64_t key, std::wstring path, std::int64_t time) {
  if (std::optional<FileRename> rename = unconfirmed_.Take(key);
      rename && rename->to && native::EqualsIgnoringCase(*rename->to, path)) {
    rename->end = time;
    RenameFile(*rename);
  }
  file_keys_.Set(key, Share(std::move(path)), time);
}

void EventNames::EraseFileKey(std::uint64_t key, std::wstring_view deleted, std::int64_t time) {
  const FileRename* unconfirmed = unconfirmed_.Find(key);
  const bool renamed = unconfirmed != nullptr && unconfirmed->from &&
                       native::EqualsIgnoringCase(*unconfirmed->from, deleted);
  const Found known = file_keys_.Find(key);
  const bool current = known.name && native::EqualsIgnoringCase(*known.name, deleted);
  if (!deleted.empty() && (renamed || (!current && renames_.Deleted(key, deleted, time)))) {
    return;
  }
  file_keys_.Erase(key, time);
  renames_.Erase(key, time);
}

EventNames::Found EventNames::Key(std::uint64_t object) {
  Found found = keys_.Find(object);
  if (found.name && IsWholeKey(*found.name)) {
    return found;
  }
  Found block = blocks_.Find(object);
  return block.name && (!found.name || IsWholeKey(*block.name)) ? block : found;
}

void EventNames::SetKey(std::uint64_t object, std::wstring name, std::int64_t time) {
  if (name.empty()) {
    keys_.Erase(object, time);
    return;
  }
  keys_.Set(object, Share(std::move(name)), time);
}

void EventNames::LearnKey(std::uint64_t object, std::wstring name, const Learned& when) {
  const Found known = keys_.Find(object);
  if (!known.name || !IsWholeKey(*known.name) || known.time < when.gap) {
    keys_.Set(object, Share(std::move(name)), when.time);
  }
}

void EventNames::SetControlBlock(std::uint64_t block, std::wstring name, std::int64_t time) {
  blocks_.Set(block, Share(std::move(name)), time);
}

bool IsWholeKey(std::wstring_view name) {
  return name.size() >= kRegistryRoot.size() &&
         std::ranges::equal(name.substr(0, kRegistryRoot.size()), kRegistryRoot, {}, Upper) &&
         (name.size() == kRegistryRoot.size() || name.at(kRegistryRoot.size()) == L'\\');
}

std::wstring JoinKey(std::wstring_view base, std::wstring_view relative) {
  if (base.empty() || IsWholeKey(relative)) {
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
