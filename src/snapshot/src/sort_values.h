#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>

#include "qi/enrich/file_facts.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/process_activity.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

// A row's value in the sort column; monostate for none, which sorts last in both directions.
using SortValue =
    std::variant<std::monostate, std::uint64_t, std::int64_t, double, std::wstring_view>;

// What a row's sort value reads beside the row; each pointer outlives the call, a null one gives
// no value.
struct SortInputs {
  const PseudoRowNames* names = nullptr;
  const enrich::FileFacts* file = nullptr;
  const ProcessTraffic* traffic = nullptr;
  const ProcessDisk* disk = nullptr;
};

// The Idle and Interrupts rows, which have no process behind them.
[[nodiscard]] inline bool IsPseudo(const ProcessRow& row) noexcept {
  return row.kind == RowKind::kIdle || row.kind == RowKind::kInterrupts;
}

// `row`'s rate, both directions; nullopt for a pseudo row, whose cell is blank, and for a process
// the session did not count.
template <typename Counts>
[[nodiscard]] std::optional<std::uint64_t> CountedRateOf(const ProcessRow& row,
                                                         const ProcessActivity<Counts>* counted) {
  return counted != nullptr && !IsPseudo(row) ? counted->RateOf(row.key) : std::nullopt;
}

// `row`'s value in `column`. kMemoryPercent sorts as the private working set, kNetwork and
// kDisk by the rate of both directions: 0 for a row the session did not count, pseudo rows
// included, once the table's rates are known, and no value for it before.
[[nodiscard]] SortValue SortValueOf(const ProcessRow& row, ProcessColumn column,
                                    const SortInputs& inputs);
// Two values of one column, both known; texts without case.
[[nodiscard]] std::weak_ordering CompareSortValues(const SortValue& a, const SortValue& b);

}  // namespace qi::snapshot
