#include "qi/capture/csv_exporter.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "csv_rows.h"
#include "qi/capture/event_store.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/replacing_file.h"
#include "qi/native/text.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorCancelled = 1223;  // ERROR_CANCELLED
constexpr std::uint64_t kRowsPerLook = 1024;
constexpr std::size_t kPartBytes = std::size_t{1} << 20;
constexpr std::string_view kLineEnd = "\r\n";

[[nodiscard]] Result<void> WriteText(native::ReplacingFile& file, std::string_view text) {
  return file.Write(std::as_bytes(std::span(text)));
}

}  // namespace

CsvExporter::CsvExporter(CsvFormat format, LogSink* log) : format_(std::move(format)), log_(log) {}

std::wstring CsvExporter::Header() const {
  constexpr std::int32_t kMinutesPerHour = 60;
  const std::int32_t minutes = std::abs(format_.offset_minutes);
  return std::format(
      L"Time (UTC{}{:02}:{:02}),Process,PID,TID,Operation,Path,Result,Detail,Duration,Parent PID,"
      L"Command Line{}",
      format_.offset_minutes < 0 ? L'-' : L'+', minutes / kMinutesPerHour,
      minutes % kMinutesPerHour, format_.stacks ? L",Stack" : L"");
}

Result<CsvFile> CsvExporter::Write(const StoreView& rows, const std::wstring& path,
                                   const std::stop_token& stop, const Progress& progress) const {
  Result<native::ReplacingFile> file = native::ReplacingFile::Create(
      path, {.readers = native::Readers::kUserAndAdministrators, .log = log_});
  if (!file) {
    return std::unexpected(file.error());
  }
  return Write(rows, *std::move(file), stop, progress);
}

Result<CsvFile> CsvExporter::Write(const StoreView& rows, native::ReplacingFile file,
                                   const std::stop_token& stop, const Progress& progress) const {
  const auto canceled = [] {
    return std::unexpected(Error::Win32(kErrorCancelled, L"export of the capture canceled"));
  };
  const std::uint64_t first = rows.first();
  const std::uint64_t total = rows.end() - first;
  const Result<std::string> header = native::Utf16ToUtf8(Header(), native::InvalidText::kReplace);
  if (!header) {
    return std::unexpected(header.error());
  }
  detail::CsvRows lines(format_);
  std::string part = *header;
  part += kLineEnd;
  for (std::uint64_t written = 0; written < total; ++written) {
    if (written % kRowsPerLook == 0 && stop.stop_requested()) {
      return canceled();
    }
    if (const std::optional<EventRow> row = rows.At(first + written)) {
      lines.Append(*row, part);
      part += kLineEnd;
    }
    if (lines.error()) {
      return std::unexpected(*lines.error());
    }
    if (part.size() >= kPartBytes) {
      // Rows of a loaded capture can be megabytes each.
      if (stop.stop_requested()) {
        return canceled();
      }
      if (const Result<void> done = WriteText(file, part); !done) {
        return std::unexpected(done.error());
      }
      part.clear();
      progress(written + 1, total);
    }
  }
  if (const Result<void> done = WriteText(file, part); !done) {
    return std::unexpected(done.error());
  }
  progress(total, total);
  Result<native::PlacedFile> put = file.CommitOrKeep(stop);
  if (!put) {
    return std::unexpected(put.error());
  }
  return CsvFile{.rows = total, .path = std::move(put->path), .held = put->held};
}

}  // namespace qi::capture
