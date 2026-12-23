// The CSV line of a row, built field by field with nothing kept from row to row: what CsvRows must
// give, byte for byte.

#pragma once

#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "qi/capture/csv_exporter.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/event_text.h"
#include "qi/common/csv.h"

namespace qi::capture::test {

class CsvReference {
 public:
  explicit CsvReference(const CsvFormat& format) : format_(&format) {}

  [[nodiscard]] std::wstring Row(const EventRow& row) const {
    const StoredEvent& event = row.event();
    const std::wstring_view last = format_->stacks ? L"," : L"";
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
      const std::int64_t ticks = TicksOf(event.duration);
      duration = std::format(L"{}.{:07}", ticks / kTicks, ticks % kTicks);
    }
    const bool of_process = event.kind == EventKind::kProcessCreate ||
                            event.kind == EventKind::kProcessStart ||
                            event.kind == EventKind::kProcessExit;
    return std::format(L"{},{},{},{},{},{},{},{},{},{},{}{}{}", TimeText(event.time),
                       CsvField(FileNameOf(row.Text(process.image))), process.pid, event.tid,
                       CsvField(OperationName(event.kind)), CsvField(Shown(PathText(row))),
                       CsvField(ResultText(event)), CsvField(detail), duration,
                       of_process ? std::to_wstring(process.parent_pid) : std::wstring(),
                       of_process ? CsvField(ProcessCommandLine(row)) : std::wstring(), last,
                       format_->stacks ? CsvField(StackText(row)) : std::wstring());
  }

 private:
  static constexpr std::int64_t kTicks = 10'000'000;  // A second in FILETIME units.

  [[nodiscard]] static std::wstring_view FileNameOf(std::wstring_view path) {
    const std::size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
  }

  [[nodiscard]] static std::wstring StackText(const EventRow& row) {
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

  [[nodiscard]] std::int64_t TicksOf(std::int64_t counts) const {
    const std::int64_t frequency = format_->clock.frequency;
    return ((counts / frequency) * kTicks) + ((counts % frequency) * kTicks / frequency);
  }

  [[nodiscard]] std::wstring Shown(std::wstring_view nt_path) const {
    return format_->path_text ? format_->path_text(nt_path) : std::wstring(nt_path);
  }

  [[nodiscard]] std::wstring TimeText(std::int64_t counter) const {
    constexpr std::int64_t kSecondsPerMinute = 60;
    constexpr std::int64_t kSecondsFrom1601To1970 = 11'644'473'600;
    const native::PerformanceClock& clock = format_->clock;
    const std::int64_t ticks = static_cast<std::int64_t>(clock.system_time) +
                               TicksOf(counter - clock.counter) +
                               (format_->offset_minutes * kSecondsPerMinute * kTicks);
    const std::chrono::sys_seconds second{
        std::chrono::seconds((ticks / kTicks) - kSecondsFrom1601To1970)};
    const auto day = std::chrono::floor<std::chrono::days>(second);
    const std::chrono::year_month_day date(day);
    const std::chrono::hh_mm_ss time(second - day);
    return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:07}", static_cast<int>(date.year()),
                       static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                       time.hours().count(), time.minutes().count(), time.seconds().count(),
                       ticks % kTicks);
  }

  const CsvFormat* format_;
};

}  // namespace qi::capture::test
