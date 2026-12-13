#include <algorithm>
#include <compare>
#include <cstdint>
#include <numeric>
#include <span>
#include <string_view>
#include <vector>

#include "qi/native/text.h"
#include "qi/services/handle_service.h"

namespace qi::services {
namespace {

[[nodiscard]] std::weak_ordering CompareText(std::wstring_view left, std::wstring_view right) {
  return native::CompareIgnoringCase(left, right);
}

[[nodiscard]] std::weak_ordering Compare(const FoundHandle& left, const FoundHandle& right,
                                         const HandleOrder& order) {
  switch (order.column) {
    case HandleColumn::kProcess:
      return CompareText(left.process_name, right.process_name);
    case HandleColumn::kPid:
      return left.process.pid <=> right.process.pid;
    case HandleColumn::kHandle:
      return left.handle <=> right.handle;
    case HandleColumn::kType:
      return CompareText(left.type, right.type);
    case HandleColumn::kName:
      return order.nt_paths ? CompareText(left.nt_name, right.nt_name)
                            : CompareText(left.name, right.name);
    case HandleColumn::kAccess:
      return left.access <=> right.access;
    case HandleColumn::kObject:
      return left.object <=> right.object;
  }
  return std::weak_ordering::equivalent;
}

}  // namespace

std::vector<std::uint32_t> SortHandles(std::span<const FoundHandle> rows,
                                       const HandleOrder& order) {
  std::vector<std::uint32_t> indexes(rows.size());
  std::ranges::iota(indexes, std::uint32_t{0});
  std::ranges::stable_sort(indexes, [&rows, &order](std::uint32_t left, std::uint32_t right) {
    const std::weak_ordering compared =
        Compare(*(rows.begin() + left), *(rows.begin() + right), order);
    return order.descending ? compared > 0 : compared < 0;
  });
  return indexes;
}

}  // namespace qi::services
