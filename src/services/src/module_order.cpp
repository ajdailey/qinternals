#include <algorithm>
#include <compare>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/text.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshot.h"
#include "row_order.h"

namespace qi::services {
namespace {

[[nodiscard]] std::weak_ordering CompareText(std::wstring_view left, std::wstring_view right) {
  return native::CompareIgnoringCase(left, right);
}

[[nodiscard]] std::wstring_view PathOf(const FoundModule& module, bool nt_paths) {
  return nt_paths && !module.row.nt_path.empty() ? module.row.nt_path : module.path;
}

// A row that was not checked first, then by verdict, the trusted files last and by signer.
[[nodiscard]] std::weak_ordering CompareVerdicts(const FoundModule& left,
                                                 const FoundModule& right) {
  const auto signature = [](const FoundModule& module) {
    return module.facts && module.facts->signature ? &*module.facts->signature : nullptr;
  };
  const enrich::Signature* const a = signature(left);
  const enrich::Signature* const b = signature(right);
  if (a == nullptr || b == nullptr) {
    return (a != nullptr) <=> (b != nullptr);
  }
  const bool trusted = enrich::TrustsFile(*a);
  if (trusted != enrich::TrustsFile(*b)) {
    return trusted <=> enrich::TrustsFile(*b);
  }
  return trusted ? CompareText(a->signer, b->signer)
                 : std::weak_ordering(a->verdict <=> b->verdict);
}

[[nodiscard]] std::weak_ordering Compare(const FoundModule& left, const FoundModule& right,
                                         const ModuleOrder& order) {
  const snapshot::ModuleRow& a = left.row;
  const snapshot::ModuleRow& b = right.row;
  switch (order.column) {
    case ModuleColumn::kProcess:
      return CompareText(left.process_name, right.process_name);
    case ModuleColumn::kPid:
      return a.process.pid <=> b.process.pid;
    case ModuleColumn::kBase:
      return a.base <=> b.base;
    case ModuleColumn::kSize:
      return a.size <=> b.size;
    case ModuleColumn::kKind:
      return a.kind != b.kind ? a.kind <=> b.kind : a.image_resource <=> b.image_resource;
    case ModuleColumn::kPath:
      return CompareText(PathOf(left, order.nt_paths), PathOf(right, order.nt_paths));
    case ModuleColumn::kArchitecture:
      return a.architecture <=> b.architecture;
    case ModuleColumn::kRelocation:
      return a.relocation <=> b.relocation;
    case ModuleColumn::kLoadCount:
      return a.load_count <=> b.load_count;
    case ModuleColumn::kLoadReason:
      return a.load_reason <=> b.load_reason;
    case ModuleColumn::kVerified:
      return CompareVerdicts(left, right);
  }
  return std::weak_ordering::equivalent;
}

[[nodiscard]] std::pair<ProcessKey, std::uint64_t> BaseOf(const FoundModule& module) {
  return {module.row.process, module.row.base};
}

}  // namespace

std::vector<std::uint32_t> SortModules(std::span<const FoundModule> rows,
                                       const ModuleOrder& order) {
  return detail::SortedIndexes(rows, order.descending,
                               [&order](const FoundModule& left, const FoundModule& right) {
                                 return Compare(left, right, order);
                               });
}

std::vector<std::uint32_t> IndexByBase(std::span<const FoundModule> rows) {
  return detail::SortedIndexes(rows, false, [](const FoundModule& left, const FoundModule& right) {
    return std::weak_ordering(BaseOf(left) <=> BaseOf(right));
  });
}

std::span<const std::uint32_t> RowsAt(std::span<const FoundModule> rows,
                                      std::span<const std::uint32_t> by_base,
                                      const ProcessKey& process, std::uint64_t base) {
  const auto found = std::ranges::equal_range(
      by_base, std::pair(process, base), std::less{},
      [rows](std::uint32_t index) { return BaseOf(*(rows.begin() + index)); });
  return {found.begin(), found.end()};
}

}  // namespace qi::services
