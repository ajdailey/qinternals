#include "module_list.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

namespace qi::capture::detail {
namespace {

[[nodiscard]] std::uint64_t BaseOf(const std::unique_ptr<const ModuleInfo>& module) {
  return module->base;
}

[[nodiscard]] std::size_t TextBytes(const std::unique_ptr<const ModuleInfo>& module) {
  return module->path.size() * sizeof(wchar_t);
}

}  // namespace

std::ptrdiff_t ModuleList::Load(std::uint64_t id, std::uint64_t base, std::uint64_t size,
                                std::wstring path) {
  auto first = std::ranges::lower_bound(modules_, base, {}, BaseOf);
  if (first != modules_.begin()) {
    const ModuleInfo& before = **std::prev(first);
    if (base - before.base < before.size) {
      --first;
    }
  }
  text_bytes_ += path.size() * sizeof(wchar_t);
  auto last = first;
  while (last != modules_.end() &&
         ((*last)->base < base || (*last)->base - base < size || (*last)->base == base)) {
    text_bytes_ -= TextBytes(*last);
    ++last;
  }
  const std::ptrdiff_t replaced = std::distance(first, last);
  const auto at = modules_.erase(first, last);
  modules_.insert(at, std::make_unique<const ModuleInfo>(ModuleInfo{
                          .id = id, .base = base, .size = size, .path = std::move(path)}));
  version_ = id;
  return 1 - replaced;
}

bool ModuleList::Overlaps(std::uint64_t base, std::uint64_t size) const {
  const auto after = std::ranges::lower_bound(modules_, base, {}, BaseOf);
  return Find(base) != nullptr || (after != modules_.end() && (*after)->base - base < size);
}

bool ModuleList::Has(std::uint64_t base, std::uint64_t size) const {
  const ModuleInfo* module = Find(base);
  return module != nullptr && module->base == base && module->size == size;
}

bool ModuleList::Unload(const ModuleUnload& unload) {
  const auto at = std::ranges::lower_bound(modules_, unload.base, {}, BaseOf);
  if (at == modules_.end() || (*at)->base != unload.base) {
    return false;
  }
  text_bytes_ -= TextBytes(*at);
  modules_.erase(at);
  version_ = unload.id;
  return true;
}

const ModuleInfo* ModuleList::Find(std::uint64_t address) const {
  const auto after = std::ranges::upper_bound(modules_, address, {}, BaseOf);
  if (after == modules_.begin()) {
    return nullptr;
  }
  const ModuleInfo& module = **std::prev(after);
  return address - module.base < module.size ? &module : nullptr;
}

}  // namespace qi::capture::detail
