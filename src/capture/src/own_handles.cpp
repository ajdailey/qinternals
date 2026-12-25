#include "own_handles.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace qi::capture::detail {

std::vector<OpenObject> ObjectsOf(std::vector<OwnHandle> own,
                                  const std::vector<native::SystemHandle>& table,
                                  std::uint32_t own_pid) {
  std::ranges::sort(own, {}, &OwnHandle::value);
  std::vector<OpenObject> objects;
  objects.reserve(own.size());
  for (const native::SystemHandle& row : table) {
    if (row.pid != own_pid || row.object == 0) {
      continue;
    }
    const auto found = std::ranges::lower_bound(own, row.value, {}, &OwnHandle::value);
    if (found != own.end() && found->value == row.value) {
      objects.push_back({.object = row.object, .name = std::move(found->name)});
    }
  }
  std::ranges::sort(objects, {}, &OpenObject::object);
  const auto repeated = std::ranges::unique(objects, {}, &OpenObject::object);
  objects.erase(repeated.begin(), repeated.end());
  return objects;
}

}  // namespace qi::capture::detail
