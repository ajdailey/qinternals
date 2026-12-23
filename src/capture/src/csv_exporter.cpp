#include "qi/capture/csv_exporter.h"

#include <chrono>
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

#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/event_text.h"
#include "qi/common/csv.h"
#include "qi/common/error.h"
#include "qi/native/replacing_file.h"
#include "qi/native/text.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorCancelled = 1223;       // ERROR_CANCELLED
constexpr std::int64_t kTicksPerSecond = 10'000'000;  // FILETIME units.
constexpr std::int64_t kSecondsFrom1601To1970 =
    11'644'473'600;  // FILETIME's epoch to the system's.
constexpr std::uint64_t kRowsPerLook = 1024;
constexpr std::size_t kPartCharacters = std::size_t{1} << 20;
constexpr std::wstring_view kLineEnd = L"\r\n";

// `counts` of a clock with `frequency` counts a second, in 100 ns; no step overflows for a capture
// of any length.
[[nodiscard]] std::int64_t TicksOf(std::int64_t counts, std::int64_t frequency) {
  return ((counts / frequency) * kTicksPerSecond) +
         ((counts % frequency) * kTicksPerSecond / frequency);
}

[[nodiscard]] std::wstring_view FileNameOf(std::wstring_view path) {
  const std::size_t slash = path.find_last_of(L'\\');
  return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
}

[[nodiscard]] bool IsProcessRow(EventKind kind) {
  return kind == EventKind::kProcessCreate || kind == EventKind::kProcessStart ||
         kind == EventKind::kProcessExit;
}

[[nodiscard]] std::wstring StackText(const EventRow& row) {
  std::wstring text;
  for (const FrameRow& frame : row.Frames()) {
    text += text.empty() ? L"" : L"; ";
    const std::optional<ModuleRow> module = row.Module(frame.module);
    text += module ? std::format(L"{}+0x{:X}", FileNameOf(row.Text(module->path)),
                                 frame.address - module->base)
                   : std::format(L"0x{:X}", frame.address);
  }
  return text;
}

[[nodiscard]] Result<void> WriteText(native::ReplacingFile& file, std::wstring_view text) {
  const Result<std::string> bytes = native::Utf16ToUtf8(text, native::InvalidText::kReplace);
  return bytes ? file.Write(std::as_bytes(std::span(*bytes))) : std::unexpected(bytes.error());
}

}  // namespace

CsvExporter::CsvExporter(CsvFormat format) : format_(std::move(format)) {}

std::wstring CsvExporter::Header() const {
  constexpr std::int32_t kMinutesPerHour = 60;
  const std::int32_t minutes = std::abs(format_.offset_minutes);
  return std::format(
      L"Time (UTC{}{:02}:{:02}),Process,PID,TID,Operation,Path,Result,Detail,Duration,Parent PID,"
      L"Command Line{}",
      format_.offset_minutes < 0 ? L'-' : L'+', minutes / kMinutesPerHour,
      minutes % kMinutesPerHour, format_.stacks ? L",Stack" : L"");
}

std::wstring CsvExporter::Shown(std::wstring_view nt_path) const {
  return format_.path_text ? format_.path_text(nt_path) : std::wstring(nt_path);
}

std::wstring CsvExporter::TimeText(std::int64_t counter) const {
  constexpr std::int64_t kSecondsPerMinute = 60;
  const native::PerformanceClock& clock = format_.clock;
  const std::int64_t ticks = static_cast<std::int64_t>(clock.system_time) +
                             TicksOf(counter - clock.counter, clock.frequency) +
                             (format_.offset_minutes * kSecondsPerMinute * kTicksPerSecond);
  const std::chrono::sys_seconds second{
      std::chrono::seconds((ticks / kTicksPerSecond) - kSecondsFrom1601To1970)};
  const auto day = std::chrono::floor<std::chrono::days>(second);
  const std::chrono::year_month_day date(day);
  const std::chrono::hh_mm_ss time(second - day);
  return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:07}", static_cast<int>(date.year()),
                     static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                     time.hours().count(), time.minutes().count(), time.seconds().count(),
                     ticks % kTicksPerSecond);
}

std::wstring CsvExporter::Row(const EventRow& row) const {
  const StoredEvent& event = row.event();
  const std::wstring_view last = format_.stacks ? L"," : L"";
  if (event.kind == EventKind::kDropped) {
    return std::format(L"{},,,,,,,{},,,{}", TimeText(event.time), CsvField(MarkerText(event)),
                       last);
  }
  const ProcessRow process = row.Process();
  std::wstring detail;
  for (const DetailField& field : DetailFields(row)) {
    detail += std::format(L"{}{}: {}", detail.empty() ? L"" : L"; ", field.name,
                          field.nt_path ? Shown(field.value) : field.value);
  }
  std::wstring duration;
  if (event.duration != kNoDuration) {
    const std::int64_t ticks = TicksOf(event.duration, format_.clock.frequency);
    duration = std::format(L"{}.{:07}", ticks / kTicksPerSecond, ticks % kTicksPerSecond);
  }
  const bool of_process = IsProcessRow(event.kind);
  return std::format(L"{},{},{},{},{},{},{},{},{},{},{}{}{}", TimeText(event.time),
                     CsvField(FileNameOf(row.Text(process.image))), process.pid, event.tid,
                     CsvField(OperationName(event.kind)), CsvField(Shown(PathText(row))),
                     CsvField(ResultText(event)), CsvField(detail), duration,
                     of_process ? std::to_wstring(process.parent_pid) : std::wstring(),
                     of_process ? CsvField(ProcessCommandLine(row)) : std::wstring(), last,
                     format_.stacks ? CsvField(StackText(row)) : std::wstring());
}

Result<std::uint64_t> CsvExporter::Write(const StoreView& rows, const std::wstring& path,
                                         const std::stop_token& stop,
                                         const Progress& progress) const {
  const auto canceled = [] {
    return std::unexpected(Error::Win32(kErrorCancelled, L"export of the capture canceled"));
  };
  Result<native::ReplacingFile> file = native::ReplacingFile::Create(path);
  if (!file) {
    return std::unexpected(file.error());
  }
  const std::uint64_t first = rows.first();
  const std::uint64_t total = rows.end() - first;
  std::wstring part = Header();
  part += kLineEnd;
  for (std::uint64_t written = 0; written < total; ++written) {
    if (written % kRowsPerLook == 0 && stop.stop_requested()) {
      return canceled();
    }
    if (const std::optional<EventRow> row = rows.At(first + written)) {
      part += Row(*row);
      part += kLineEnd;
    }
    if (part.size() >= kPartCharacters) {
      if (const Result<void> done = WriteText(*file, part); !done) {
        return std::unexpected(done.error());
      }
      part.clear();
      progress(written + 1, total);
    }
  }
  if (const Result<void> done = WriteText(*file, part); !done) {
    return std::unexpected(done.error());
  }
  progress(total, total);
  if (stop.stop_requested()) {
    return canceled();
  }
  if (const Result<void> replaced = file->Commit(); !replaced) {
    return std::unexpected(replaced.error());
  }
  return total;
}

}  // namespace qi::capture
