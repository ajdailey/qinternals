#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/capture/event_store.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/performance_clock.h"

namespace qi::native {
class ReplacingFile;
}  // namespace qi::native

namespace qi::capture {

// How a capture's rows read as CSV.
struct CsvFormat {
  native::PerformanceClock clock{};  // CaptureView::clock.
  std::int32_t offset_minutes = 0;   // Local time, in minutes east of UTC, for every row.
  bool stacks = true;                // Whether there is a Stack column.
  // The form of an NT path or key name to write; empty keeps it.
  std::function<std::wstring(std::wstring_view nt_path)> path_text{};
};

// What an export of a loaded capture leaves free on the volume it writes to. The author of a small
// capture file can make its CSV many GB. A recording is written without these limits: its rows are
// in memory alone, so what the volume takes is saved.
struct CsvSpaceLimits {
  static constexpr std::uint64_t kAlways = std::uint64_t{256} << 20;
  static constexpr std::uint64_t kKept = std::uint64_t{1} << 30;

  std::uint64_t always = kAlways;  // A file up to this size is limited by the disk alone.
  std::uint64_t kept =
      kKept;  // Bytes that stay free beside a larger one; at most 5% of the volume.
};

// A file CsvExporter wrote.
struct CsvFile {
  std::uint64_t rows = 0;
  std::wstring path{};  // Another than the one asked for when that name could not be had.
  bool held = false;    // native::PlacedFile::held.
};

// A capture's rows as a CSV file: UTF-8 without a byte order mark, CRLF, one header row, each field
// through CsvField. The columns and their words are fixed data, the same in every language:
//
//   Time (UTC+01:00), Process, PID, TID, Operation, Path, Result, Detail, Duration, Parent PID,
//   Command Line, Stack
//
// The time has 100 ns digits and the zone's offset is in its header alone. Duration is in seconds,
// empty without one. Parent PID and Command Line are those of the row's process, on process rows
// only. Stack has the innermost frame first, as module+0xoffset or an address without a module,
// "; " between frames. A gap marker is a row with a time and its text in Detail.
class CsvExporter {
 public:
  // Rows written so far, and of how many; called after each chunk written to the file.
  using Progress = std::function<void(std::uint64_t written, std::uint64_t total)>;

  // `log`, if not null, is ReplacingOptions::log of the files Write creates. `limits` are for the
  // rows of a loaded capture; without them only the volume's own errors limit the file.
  explicit CsvExporter(CsvFormat format, LogSink* log = nullptr,
                       std::optional<CsvSpaceLimits> limits = std::nullopt);

  [[nodiscard]] std::wstring Header() const;

  // Writes `rows` to `file` and puts it at its path last, or where ReplacingFile::CommitOrKeep
  // leaves it when that fails. Fails with ERROR_CANCELLED once `stop`
  // is requested, looked at every 1,024 rows, before each part of 1 MiB and by CommitOrKeep, with
  // the file's error, or, with limits, with ERROR_FILE_TOO_LARGE for want of space: before the
  // first byte when half the estimated size cannot be written within CsvSpaceLimits, and before a
  // part that would go beyond them. Its path is then as it was, and the temporary file is deleted.
  // A volume whose space cannot be read is limited by its own errors. Blocks: call it from a
  // worker.
  [[nodiscard]] Result<CsvFile> Write(const StoreView& rows, native::ReplacingFile file,
                                      const std::stop_token& stop, const Progress& progress) const;
  // Write to a new file at `path`, which this user, administrators and SYSTEM may open
  // (native::Readers::kUserAndAdministrators).
  [[nodiscard]] Result<CsvFile> Write(const StoreView& rows, const std::wstring& path,
                                      const std::stop_token& stop, const Progress& progress) const;

 private:
  CsvFormat format_;
  LogSink* log_;
  std::optional<CsvSpaceLimits> limits_;
};

}  // namespace qi::capture
