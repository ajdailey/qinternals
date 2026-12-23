#include "csv_rows.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/capture/event.h"
#include "qi/capture/event_text.h"
#include "qi/common/csv.h"
#include "qi/common/expected.h"
#include "qi/native/text.h"

namespace qi::capture::detail {
namespace {

constexpr std::int64_t kTicksPerSecond = 10'000'000;  // FILETIME units.
constexpr std::int64_t kSecondsFrom1601To1970 =
    11'644'473'600;  // FILETIME's epoch to the system's.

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

constexpr std::size_t kMostDigits = 20;  // Of a 64-bit number, its sign among them.

// `value` with zeros before it up to `width` characters, a sign among them.
template <typename Number>
void AppendNumber(Number value, std::string& to, std::size_t width = 0) {
  std::array<char, kMostDigits> digits{};
  const std::to_chars_result end =
      std::to_chars(digits.data(), std::to_address(digits.end()), value);
  std::string_view text(digits.data(), static_cast<std::size_t>(end.ptr - digits.data()));
  if (text.starts_with('-')) {
    to.push_back('-');
    text.remove_prefix(1);
    width -= std::min<std::size_t>(width, 1);
  }
  to.append(width - std::min(width, text.size()), '0');
  to += text;
}

// 0x and the digits in upper case.
void AppendHex(std::uint64_t value, std::string& to) {
  constexpr int kHexadecimal = 16;
  std::array<char, kMostDigits> digits{};
  const std::to_chars_result end =
      std::to_chars(digits.data(), std::to_address(digits.end()), value, kHexadecimal);
  to += "0x";
  std::ranges::transform(
      std::string_view(digits.data(), static_cast<std::size_t>(end.ptr - digits.data())),
      std::back_inserter(to), [](char digit) {
        constexpr char kUpper = 'a' - 'A';
        return digit >= 'a' ? static_cast<char>(digit - kUpper) : digit;
      });
}

// Seven digits after a point: the ticks of a second.
void AppendFraction(std::int64_t ticks, std::string& to) {
  constexpr std::size_t kDigits = 7;
  to.push_back('.');
  AppendNumber(ticks % kTicksPerSecond, to, kDigits);
}

[[nodiscard]] std::string SecondText(std::int64_t second) {
  const std::chrono::sys_seconds time{std::chrono::seconds(second)};
  const auto day = std::chrono::floor<std::chrono::days>(time);
  const std::chrono::year_month_day date(day);
  const std::chrono::hh_mm_ss of_day(time - day);
  return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", static_cast<int>(date.year()),
                     static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                     of_day.hours().count(), of_day.minutes().count(), of_day.seconds().count());
}

}  // namespace

CsvRows::CsvRows(CsvFormat format) : format_(std::move(format)) {}

void CsvRows::Append(const EventRow& row, std::string& to) {
  if (segment_ != &row.segment()) {
    segment_ = &row.segment();
    processes_.Clear();
    paths_.Clear();
    path_numbers_ = {};
    frames_.Clear();
  }
  const StoredEvent& event = row.event();
  AppendTime(event.time, to);
  if (event.kind == EventKind::kDropped) {
    to += ",,,,,,,";
    AppendField(MarkerText(event), to);
    to += format_.stacks ? ",,,," : ",,,";
    return;
  }
  to.push_back(',');
  AppendProcess(row, to);
  to.push_back(',');
  AppendNumber(event.tid, to);
  to.push_back(',');
  AppendField(OperationName(event.kind), to);
  to.push_back(',');
  AppendPath(row, to);
  to.push_back(',');
  AppendField(ResultText(event), to);
  to.push_back(',');
  AppendDetail(row, to);
  to.push_back(',');
  if (event.duration != kNoDuration) {
    AppendDuration(event.duration, to);
  }
  to.push_back(',');
  if (IsProcessRow(event.kind)) {
    AppendNumber(row.Process().parent_pid, to);
    to.push_back(',');
    AppendField(ProcessCommandLine(row), to);
  } else {
    to.push_back(',');
  }
  if (format_.stacks) {
    to.push_back(',');
    AppendStack(row, to);
  }
}

void CsvRows::AppendTime(std::int64_t counter, std::string& to) {
  constexpr std::int64_t kSecondsPerMinute = 60;
  const native::PerformanceClock& clock = format_.clock;
  const std::int64_t ticks = static_cast<std::int64_t>(clock.system_time) +
                             TicksOf(counter - clock.counter, clock.frequency) +
                             (format_.offset_minutes * kSecondsPerMinute * kTicksPerSecond);
  const std::int64_t second = (ticks / kTicksPerSecond) - kSecondsFrom1601To1970;
  if (second_text_.empty() || second != second_) {
    second_ = second;
    second_text_ = SecondText(second);
  }
  to += second_text_;
  AppendFraction(ticks, to);
}

void CsvRows::AppendDuration(std::int64_t duration, std::string& to) const {
  const std::int64_t ticks = TicksOf(duration, format_.clock.frequency);
  AppendNumber(ticks / kTicksPerSecond, to);
  AppendFraction(ticks, to);
}

void CsvRows::AppendProcess(const EventRow& row, std::string& to) {
  const std::uint32_t number = row.event().process;
  if (const std::optional<std::string_view> known = processes_.Find(number)) {
    to += *known;
    return;
  }
  const ProcessRow process = row.Process();
  field_.clear();
  AppendField(FileNameOf(row.Text(process.image)), field_);
  field_.push_back(',');
  AppendNumber(process.pid, field_);
  to += field_;
  processes_.Set(number, field_);
}

void CsvRows::AppendPath(const EventRow& row, std::string& to) {
  const StoredEvent& event = row.event();
  if (event.path == 0) {
    AppendField(Shown(PathText(row)), to);
    return;
  }
  const std::uint64_t key =
      (std::uint64_t{event.path} << 1U) | ((event.flags & event_flag::kPartialPath) != 0 ? 1U : 0U);
  std::optional<std::uint32_t> number = path_numbers_.Find(key);
  if (!number) {
    number = static_cast<std::uint32_t>(path_numbers_.size());
    path_numbers_.Set(key, *number);
  }
  if (const std::optional<std::string_view> known = paths_.Find(*number)) {
    to += *known;
    return;
  }
  field_.clear();
  AppendField(Shown(PathText(row)), field_);
  to += field_;
  paths_.Set(*number, field_);
}

void CsvRows::AppendDetail(const EventRow& row, std::string& to) {
  field_.clear();
  for (const DetailField& field : DetailFields(row)) {
    field_ += field_.empty() ? "" : "; ";
    AppendUtf8(field.name, field_);
    field_ += ": ";
    AppendUtf8(field.nt_path ? Shown(field.value) : field.value, field_);
  }
  AppendCsvField(field_, to);
}

void CsvRows::AppendStack(const EventRow& row, std::string& to) {
  stack_.clear();
  row.FrameNumbers(stack_frames_);
  for (const std::uint32_t frame : stack_frames_) {
    stack_ += stack_.empty() ? "" : "; ";
    AppendFrame(row, frame);
  }
  AppendCsvField(stack_, to);
}

void CsvRows::AppendFrame(const EventRow& row, std::uint32_t frame) {
  if (const std::optional<std::string_view> known = frames_.Find(frame)) {
    stack_ += *known;
    return;
  }
  field_.clear();
  const FrameRow at = row.Frame(frame);
  if (const std::optional<ModuleRow> module = row.Module(at.module)) {
    AppendUtf8(FileNameOf(row.Text(module->path)), field_);
    field_.push_back('+');
    AppendHex(at.address - module->base, field_);
  } else {
    AppendHex(at.address, field_);
  }
  stack_ += field_;
  frames_.Set(frame, field_);
}

void CsvRows::AppendField(std::wstring_view text, std::string& to) {
  text_.clear();
  AppendUtf8(text, text_);
  AppendCsvField(text_, to);
}

void CsvRows::AppendUtf8(std::wstring_view text, std::string& to) {
  constexpr wchar_t kFirstNotAscii = 0x80;
  const std::size_t before = to.size();
  to.resize(before + text.size());
  wchar_t all = 0;
  std::ranges::transform(text, to.begin() + static_cast<std::ptrdiff_t>(before), [&all](wchar_t c) {
    all = static_cast<wchar_t>(all | c);
    return static_cast<char>(c);
  });
  if (all < kFirstNotAscii) {
    return;
  }
  to.resize(before);
  Result<std::string> bytes = native::Utf16ToUtf8(text, native::InvalidText::kReplace);
  if (bytes) {
    to += *bytes;
  } else if (!error_) {
    error_ = std::move(bytes).error();
  }
}

std::wstring CsvRows::Shown(std::wstring_view nt_path) const {
  return format_.path_text ? format_.path_text(nt_path) : std::wstring(nt_path);
}

}  // namespace qi::capture::detail
