#include "csv_space.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numeric>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

#include "csv_rows.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kErrorFileTooLarge = 223;  // ERROR_FILE_TOO_LARGE
constexpr std::uint64_t kLeastShare = 20;          // KeptFree is at most a volume's 20th part.

[[nodiscard]] std::wstring SizeOf(std::uint64_t bytes) {
  constexpr std::uint64_t kMib = std::uint64_t{1} << 20;
  constexpr std::uint64_t kGib = std::uint64_t{1} << 30;
  return bytes < kGib
             ? std::format(L"{} MB", bytes / kMib)
             : std::format(L"{:.1f} GB", static_cast<double>(bytes) / static_cast<double>(kGib));
}

[[nodiscard]] Error NoSpace(std::wstring file, const native::VolumeSpace& space,
                            const CsvSpaceLimits& limits) {
  file += std::format(L", {} is free on its disk, and {} must stay free", SizeOf(space.free),
                      SizeOf(KeptFree(space.total, limits)));
  return Error::Win32(kErrorFileTooLarge, std::move(file));
}

}  // namespace

std::uint64_t EstimatedCsvBytes(const StoreView& rows, const CsvFormat& format,
                                const std::stop_token& stop) {
  constexpr std::uint64_t kMostRows = 1024;
  constexpr std::size_t kMostBytes = std::size_t{64} << 20;
  // Steps of the golden ratio spread any number of rows evenly. Without a common divisor with the
  // total they keep step with no pattern in the rows.
  constexpr double kStep = 0.6180339887498949;
  const std::uint64_t total = rows.end() - rows.first();
  auto step = static_cast<std::uint64_t>(static_cast<double>(total) * kStep) + 1;
  while (std::gcd(step, total) > 1) {
    ++step;
  }
  CsvRows lines(format);
  std::string line;
  std::size_t bytes = 0;
  std::uint64_t taken = 0;
  std::uint64_t at = 0;
  while (taken < std::min(total, kMostRows) && bytes < kMostBytes && !stop.stop_requested()) {
    if (const std::optional<EventRow> row = rows.At(rows.first() + at)) {
      line.clear();
      lines.Append(*row, line);
      bytes += line.size() + 2;  // The line end.
    }
    ++taken;
    at = (at + step) % total;
  }
  return taken == 0
             ? 0
             : static_cast<std::uint64_t>(static_cast<double>(bytes) / static_cast<double>(taken) *
                                          static_cast<double>(total));
}

std::uint64_t KeptFree(std::uint64_t total, const CsvSpaceLimits& limits) noexcept {
  return std::min(limits.kept, total / kLeastShare);
}

std::optional<Error> RefusedAtStart(std::uint64_t estimated, const native::VolumeSpace& space,
                                    const CsvSpaceLimits& limits) {
  const std::uint64_t kept = KeptFree(space.total, limits);
  const std::uint64_t room = std::max(space.free - std::min(space.free, kept), limits.always);
  if (estimated / 2 <= room) {
    return std::nullopt;
  }
  return NoSpace(std::format(L"the CSV file would have about {}", SizeOf(estimated)), space,
                 limits);
}

std::optional<Error> RefusedPart(std::uint64_t written, std::uint64_t part,
                                 const native::VolumeSpace& space, const CsvSpaceLimits& limits) {
  if (written + part <= limits.always || space.free >= part + KeptFree(space.total, limits)) {
    return std::nullopt;
  }
  return NoSpace(std::format(L"the CSV file has {} so far", SizeOf(written)), space, limits);
}

}  // namespace qi::capture::detail
