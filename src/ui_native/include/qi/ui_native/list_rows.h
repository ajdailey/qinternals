#pragma once

#include <cstdint>
#include <optional>

namespace qi::ui_native {

// The row, from 0, that child id `child` names when UI Automation asks an annotation server
// (IAccPropServer, ANNO_CONTAINER) on a list view for a row's UI Automation property: 16 times the
// row's number from 1 (undocumented; MSAA's own ids are 1 to n). nullopt for any other id, the
// list's own 0 included. The row can be past the list's last: the caller checks.
[[nodiscard]] std::optional<int> RowOfAnnotatedChild(std::uint32_t child) noexcept;

}  // namespace qi::ui_native
