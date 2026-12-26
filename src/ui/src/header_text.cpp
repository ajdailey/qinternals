#include "qi/ui/header_text.h"

#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

#include "qi/controllers/processes_controller.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using snapshot::ProcessColumn;

constexpr double kBytesPerMbps = 1'000'000.0 / 8;  // Bytes per second in 1 Mbps.
constexpr double kWholeMbps = 100.0;               // From here on, no decimal.

[[nodiscard]] std::wstring PercentText(const controllers::SystemFigure& figure,
                                       const std::wstring& title, const std::wstring& pattern) {
  return figure.percent ? Filled(pattern, std::format(L"{:.0f}", *figure.percent)) : title;
}

[[nodiscard]] std::wstring MbpsText(std::uint64_t bytes_per_second) {
  if (bytes_per_second == 0) {
    return L"0";
  }
  constexpr double kTenths = 10.0;
  const double tenths =
      std::round(static_cast<double>(bytes_per_second) / kBytesPerMbps * kTenths) / kTenths;
  return tenths < kWholeMbps ? std::format(L"{:.1f}", tenths) : std::format(L"{:.0f}", tenths);
}

}  // namespace

HeaderWords HeaderWords::Load() {
  return HeaderWords{.cpu_title = Text(IDS_COLUMN_CPU),
                     .cpu = Text(IDS_HEADER_CPU),
                     .memory_title = Text(IDS_COLUMN_MEMORY_PERCENT),
                     .memory = Text(IDS_HEADER_MEMORY),
                     .disk_title = Text(IDS_COLUMN_DISK),
                     .disk = Text(IDS_HEADER_DISK),
                     .network_title = Text(IDS_COLUMN_NETWORK),
                     .network = Text(IDS_HEADER_NETWORK)};
}

std::optional<std::wstring> HeaderTotalText(ProcessColumn column,
                                            const controllers::ProcessesState& state,
                                            const HeaderWords& words) {
  switch (column) {
    case ProcessColumn::kCpu:
      return PercentText(state.cpu, words.cpu_title, words.cpu);
    case ProcessColumn::kMemoryPercent:
      return PercentText(state.memory, words.memory_title, words.memory);
    case ProcessColumn::kDisk:
      return PercentText(state.disk, words.disk_title, words.disk);
    case ProcessColumn::kNetwork:
      return state.network.bytes_per_second
                 ? Filled(words.network, MbpsText(*state.network.bytes_per_second))
                 : words.network_title;
    default:
      return std::nullopt;
  }
}

}  // namespace qi::ui
