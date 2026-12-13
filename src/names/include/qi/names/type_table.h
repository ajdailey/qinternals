#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/handles.h"

namespace qi::names {

// Type names the resolver treats apart.
inline constexpr std::wstring_view kFileType = L"File";
inline constexpr std::wstring_view kKeyType = L"Key";
inline constexpr std::wstring_view kProcessType = L"Process";
inline constexpr std::wstring_view kThreadType = L"Thread";
inline constexpr std::wstring_view kTokenType = L"Token";

// The object type names by type index (NtQueryObject(ObjectTypesInformation)), read once per
// handle snapshot: an index can name another type after a reboot.
class TypeTable {
 public:
  TypeTable() = default;
  explicit TypeTable(const std::vector<native::ObjectType>& types);

  // The name of `index`; empty when the table lacks it.
  [[nodiscard]] std::wstring_view Name(std::uint16_t index) const;
  // Every name, sorted.
  [[nodiscard]] std::vector<std::wstring> Names() const;

 private:
  std::vector<std::wstring> by_index_;
};

}  // namespace qi::names
