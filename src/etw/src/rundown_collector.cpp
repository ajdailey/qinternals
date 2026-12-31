// The map-file rundown's collector: what names a view.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/native/etw_calls.h"
#include "qi/native/text.h"

namespace qi::etw {
namespace {

// UTF-16LE bytes as text, one character per code unit.
[[nodiscard]] std::wstring Utf16(std::span<const std::byte> bytes) {
  std::u16string units(bytes.size() / sizeof(char16_t), u'\0');
  if (!units.empty()) {
    std::memcpy(units.data(), bytes.data(), units.size() * sizeof(char16_t));
  }
  return {units.begin(), units.end()};
}

[[nodiscard]] Error TooMany(std::wstring_view what) {
  constexpr std::uint32_t kErrorNotEnoughQuota = 1816;  // ERROR_NOT_ENOUGH_QUOTA
  return Error::Win32(kErrorNotEnoughQuota, std::format(L"map-file rundown: too many {}", what));
}

}  // namespace

void RundownCollector::Fail(const Error& error) {
  ++counts_.decode_failures;
  if (!counts_.first_failure) {
    counts_.first_failure = error;
  }
}

const std::wstring* RundownCollector::Keep(std::span<const std::byte> bytes) {
  std::wstring text = Utf16(bytes);
  if (const auto found = texts_.find(text); found != texts_.end()) {
    return &*found;
  }
  if (text_bytes_ + (text.size() * sizeof(wchar_t)) > kMostNameBytes) {
    Fail(TooMany(L"names"));
    return nullptr;
  }
  text_bytes_ += text.size() * sizeof(wchar_t);
  return &*texts_.insert(std::move(text)).first;
}

void RundownCollector::AddMap(const native::EtwEvent& event) {
  const Result<MapFileFields> map = ReadMapFile(event.payload, event.pointer_size);
  if (!map) {
    Fail(map.error());
    return;
  }
  if (event.opcode == file_io::kMapFileRundownEnd) {
    if (ended_.size() >= kMostViews) {
      Fail(TooMany(L"views"));
      return;
    }
    ended_.emplace(map->pid, map->view_base, map->file_key);
    return;
  }
  if (views_.size() >= kMostViews) {
    Fail(TooMany(L"views"));
    return;
  }
  views_.push_back(View{
      .pid = map->pid, .base = map->view_base, .size = map->view_size, .file_key = map->file_key});
  view_keys_.insert(map->file_key);
}

void RundownCollector::AddName(const native::EtwEvent& event) {
  const Result<FileNameFields> name = ReadFileName(event.payload, event.pointer_size);
  if (!name) {
    Fail(name.error());
    return;
  }
  // The map start events come before every FileRundown (measured on 26300); Name and FileCreate
  // events can come before their view's.
  if (name->file_object == 0 ||
      (event.opcode == file_io::kFileRundown && !view_keys_.contains(name->file_object))) {
    return;
  }
  const std::wstring* text = Keep(name->name);
  if (text == nullptr) {
    return;
  }
  const auto [kept, added] = names_.try_emplace(name->file_object, text);
  if (!added && !text->empty()) {
    kept->second = text;
  }
}

void RundownCollector::DeleteName(const native::EtwEvent& event) {
  const Result<FileNameFields> name = ReadFileName(event.payload, event.pointer_size);
  if (!name) {
    Fail(name.error());
    return;
  }
  const auto kept = names_.find(name->file_object);
  if (kept != names_.end() &&
      (name->name.empty() || native::EqualsIgnoringCase(*kept->second, Utf16(name->name)))) {
    names_.erase(kept);
  }
}

void RundownCollector::AddImage(const native::EtwEvent& event) {
  ++counts_.image_starts;
  const Result<ImageFields> image = ReadImage(event.payload, event.pointer_size);
  if (!image) {
    Fail(image.error());
    return;
  }
  if (images_.size() >= kMostViews) {
    Fail(TooMany(L"images"));
    return;
  }
  if (const std::wstring* name = Keep(image->name); name != nullptr) {
    images_.try_emplace(std::pair(image->pid, image->base),
                        LoadedImage{.size = image->size, .name = name});
  }
}

void RundownCollector::CountOther(const native::Guid& provider) {
  const auto found = std::ranges::find(counts_.others, provider, &ProviderEvents::provider);
  if (found != counts_.others.end()) {
    ++found->events;
  } else {
    counts_.others.push_back(ProviderEvents{.provider = provider, .events = 1});
  }
}

void RundownCollector::Add(const native::EtwEvent& event) {
  if (event.provider == kLostEventClass) {
    if (event.opcode >= lost_event::kEvent && event.opcode <= lost_event::kFile) {
      ++counts_.lost_notices;
    }
  }
  if (event.provider == kImageClass && event.opcode == image_op::kRundownStart) {
    AddImage(event);
  }
  if (event.provider != kFileIoClass) {
    CountOther(event.provider);
    return;
  }
  std::uint64_t& events = counts_.file_io.at(event.opcode);
  ++events;
  const auto measure = [&event, first = events == 1](PayloadSizes& sizes) {
    sizes.smallest = first ? event.payload.size() : std::min(sizes.smallest, event.payload.size());
    sizes.largest = std::max(sizes.largest, event.payload.size());
  };
  switch (event.opcode) {
    case file_io::kMapFileRundownStart:
    case file_io::kMapFileRundownEnd:
      AddMap(event);
      return;
    case file_io::kName:
      measure(counts_.name_sizes);
      break;
    case file_io::kFileCreate:
      measure(counts_.file_create_sizes);
      break;
    case file_io::kFileRundown:
      measure(counts_.file_rundown_sizes);
      break;
    case file_io::kFileDelete:
      DeleteName(event);
      return;
    default:
      return;
  }
  AddName(event);
}

bool RundownCollector::Ended(const View& view) const {
  return ended_.contains(std::tuple(view.pid, view.base, view.file_key));
}

std::wstring_view RundownCollector::ImageName(const View& view) const {
  const auto image = images_.find(std::pair(view.pid, view.base));
  return image != images_.end() && image->second.size == view.size
             ? std::wstring_view(*image->second.name)
             : std::wstring_view();
}

std::map<std::uint64_t, RundownCollector::KeyName> RundownCollector::KeyNames() const {
  std::map<std::uint64_t, KeyName> names;
  for (const View& view : views_) {
    KeyName& key = names[view.file_key];
    // An unmapped view's key or base can be another file's by the time its image event comes.
    if (view.file_key == 0 || !Ended(view)) {
      continue;
    }
    const std::wstring_view image = ImageName(view);
    if (image.empty()) {
      continue;
    }
    if (key.image.empty()) {
      key.image = image;
    } else if (!native::EqualsIgnoringCase(key.image, image)) {
      key.two_images = true;
    }
  }
  for (auto& [file_key, key] : names) {
    if (const auto event = names_.find(file_key); event != names_.end()) {
      key.event = *event->second;
    }
    key.image_not_event = !key.event.empty() && !key.image.empty() &&
                          !native::EqualsIgnoringCase(key.event, key.image);
  }
  return names;
}

std::wstring_view RundownCollector::NameOf(const View& view, const KeyName& key) const {
  if (key.two_images || !Ended(view)) {
    return {};
  }
  return key.ImageNames() ? key.image : key.event;
}

RundownCounts RundownCollector::Counts() const {
  RundownCounts counts = counts_;
  const std::map<std::uint64_t, KeyName> names = KeyNames();
  std::set<std::uint64_t> named;
  for (const View& view : views_) {
    const KeyName& key = names.at(view.file_key);
    if (!NameOf(view, key).empty()) {
      named.insert(view.file_key);
      ++(key.ImageNames() ? counts.views_named_by_image : counts.views_named_by_event);
    } else if (!Ended(view) && !key.two_images && !(key.image.empty() && key.event.empty())) {
      ++counts.views_without_end;
    }
  }
  for (const auto& [file_key, key] : names) {
    counts.keys_with_two_images += key.two_images ? 1U : 0U;
    if (key.image_not_event) {
      ++counts.keys_image_not_event;
      if (counts.name_conflicts.size() < kMostNameConflicts) {
        counts.name_conflicts.push_back(
            {.image = std::wstring(key.image), .event = std::wstring(key.event)});
      }
    }
  }
  counts.view_keys = names.size();
  counts.keys_without_name = names.size() - named.size();
  return counts;
}

std::vector<MappedView> RundownCollector::Views(std::optional<std::uint32_t> pid) const {
  const std::map<std::uint64_t, KeyName> names = KeyNames();
  std::vector<MappedView> views;
  for (const View& view : views_) {
    if (pid && view.pid != *pid) {
      continue;
    }
    const KeyName& key = names.at(view.file_key);
    const std::wstring_view name = NameOf(view, key);
    views.push_back(MappedView{.pid = view.pid,
                               .base = view.base,
                               .size = view.size,
                               .file_key = view.file_key,
                               .name_event = names_.contains(view.file_key),
                               .image_name = !name.empty() && key.ImageNames(),
                               .nt_path = std::wstring(name)});
  }
  return views;
}

}  // namespace qi::etw
