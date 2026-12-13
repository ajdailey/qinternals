#include "qi/names/type_table.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace qi::names {

TypeTable::TypeTable(const std::vector<native::ObjectType>& types) {
  for (const native::ObjectType& type : types) {
    const auto index = static_cast<std::size_t>(type.index);
    if (index >= by_index_.size()) {
      by_index_.resize(index + 1);
    }
    by_index_.at(index) = type.name;
  }
}

std::wstring_view TypeTable::Name(std::uint16_t index) const {
  return index < by_index_.size() ? std::wstring_view(by_index_.at(index)) : std::wstring_view();
}

std::vector<std::wstring> TypeTable::Names() const {
  std::vector<std::wstring> names;
  for (const std::wstring& name : by_index_) {
    if (!name.empty()) {
      names.push_back(name);
    }
  }
  std::ranges::sort(names);
  return names;
}

}  // namespace qi::names
