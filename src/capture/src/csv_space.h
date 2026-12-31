#pragma once

#include <cstdint>
#include <optional>
#include <stop_token>

#include "qi/capture/csv_exporter.h"
#include "qi/capture/event_store.h"
#include "qi/common/error.h"
#include "qi/native/replacing_file.h"

namespace qi::capture::detail {

// The size of `rows` as CSV, from the lines of at most 1,024 rows spread over them; fewer once
// their lines have 64 MiB, or when `stop` is requested. Exact in no case: rows can differ in size
// by a factor of a million.
[[nodiscard]] std::uint64_t EstimatedCsvBytes(const StoreView& rows, const CsvFormat& format,
                                              const std::stop_token& stop);

// The bytes that must stay free on a volume of `total` bytes.
[[nodiscard]] std::uint64_t KeptFree(std::uint64_t total, const CsvSpaceLimits& limits) noexcept;

// ERROR_FILE_TOO_LARGE, with the sizes, when half of `estimated` is more than can be written; half,
// so that an estimate that is too high does not refuse a file that fits.
[[nodiscard]] std::optional<Error> RefusedAtStart(std::uint64_t estimated,
                                                  const native::VolumeSpace& space,
                                                  const CsvSpaceLimits& limits);

// ERROR_FILE_TOO_LARGE, with the sizes, when `part` more bytes after `written` leave too little
// free.
[[nodiscard]] std::optional<Error> RefusedPart(std::uint64_t written, std::uint64_t part,
                                               const native::VolumeSpace& space,
                                               const CsvSpaceLimits& limits);

}  // namespace qi::capture::detail
