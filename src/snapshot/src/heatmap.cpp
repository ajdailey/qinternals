#include "qi/snapshot/heatmap.h"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace qi::snapshot {
namespace {

[[nodiscard]] float Fraction(double value, double top) noexcept {
  return top > 0 ? static_cast<float>(std::clamp(value / top, 0.0, 1.0)) : 0.0F;
}

[[nodiscard]] float Fraction(const std::optional<std::uint64_t>& value,
                             std::uint64_t top) noexcept {
  return Fraction(static_cast<double>(value.value_or(0)), static_cast<double>(top));
}

}  // namespace

HeatFractions Heat(const ProcessRow& row, const HeatScale& scale,
                   std::optional<std::uint64_t> network_rate) {
  constexpr double kPercent = 100.0;
  return {
      .cpu = row.kind == RowKind::kIdle ? 0.0F : Fraction(row.cpu_percent.value_or(0), kPercent),
      .private_bytes = Fraction(row.private_bytes, scale.physical_bytes),
      .working_set = Fraction(row.working_set, scale.physical_bytes),
      .io = Fraction(row.io_bytes_per_second, scale.io_bytes_per_second),
      .memory_percent = Fraction(row.private_working_set, scale.physical_bytes),
      .network = Fraction(network_rate, scale.network_bytes_per_second)};
}

}  // namespace qi::snapshot
