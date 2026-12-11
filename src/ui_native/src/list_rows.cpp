#include "qi/ui_native/list_rows.h"

#include <cstdint>
#include <optional>

namespace qi::ui_native {
namespace {

constexpr std::uint32_t kIdsPerRow = 16;

}  // namespace

std::optional<int> RowOfAnnotatedChild(std::uint32_t child) noexcept {
  if (child == 0 || child % kIdsPerRow != 0) {
    return std::nullopt;
  }
  return static_cast<int>(child / kIdsPerRow) - 1;
}

}  // namespace qi::ui_native
