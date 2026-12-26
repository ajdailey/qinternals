#include "qi/ui/process_cells.h"

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ratio>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/values.h"
#include "qi/services/counters.h"
#include "qi/services/network_text.h"
#include "qi/services/time_text.h"
#include "qi/snapshot/gui_resources.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using snapshot::ProcessColumn;
using snapshot::ProcessRow;
using snapshot::RowKind;

constexpr std::uint64_t kKib = 1024;
constexpr std::uint64_t kMib = kKib * kKib;
constexpr std::uint64_t kGib = kMib * kKib;
constexpr double kSmallestShown = 0.05;  // What {:.1f} rounds up to 0.1.

// Why `row`'s query failed with `error`.
[[nodiscard]] std::wstring Reason(const ProcessRow& row, const Error& error,
                                  const CellWords& words) {
  if (error.kind() == ErrorKind::kWin32) {
    switch (error.code()) {
      case ERROR_ACCESS_DENIED:
        return words.access_denied;
      case ERROR_INVALID_PARAMETER:
        // No such process, or its PID was reused: only where the open reported it.
        if (row.open_error == error) {
          return words.exited;
        }
        break;
      case snapshot::kErrorOtherSession:
        return words.other_session;
      case ERROR_NOT_SUPPORTED:
        return words.unavailable;
      default:
        break;
    }
  }
  return Filled(words.failed, error.kind() == ErrorKind::kWin32
                                  ? std::to_wstring(error.code())
                                  : std::format(L"0x{:08X}", error.code()));
}

// Why the process list has no counter of `row`: the open's error when a requested column recorded
// one. Blank for a pseudo row, which has no such counter.
[[nodiscard]] std::wstring MissingCounter(const ProcessRow& row, const CellWords& words) {
  if (row.kind == RowKind::kIdle || row.kind == RowKind::kInterrupts) {
    return {};
  }
  return row.open_error ? Reason(row, *row.open_error, words) : words.unavailable;
}

// A share above 0 with one decimal; one that rounds to 0.0 as words.below_tenth.
[[nodiscard]] std::wstring TenthsText(double value, const CellWords& words) {
  if (value <= 0) {
    return {};
  }
  return value < kSmallestShown ? words.below_tenth : std::format(L"{:.1f}", value);
}

[[nodiscard]] std::wstring CpuText(const ProcessRow& row, const CellWords& words) {
  if (!row.cpu_percent) {
    return row.kernel_time ? std::wstring() : MissingCounter(row, words);
  }
  return TenthsText(*row.cpu_percent, words);
}

[[nodiscard]] std::wstring MemoryText(const ProcessRow& row,
                                      const std::optional<std::uint64_t>& bytes,
                                      const CellWords& words) {
  return bytes ? SizeText(*bytes, words.sizes) : MissingCounter(row, words);
}

[[nodiscard]] std::wstring IoText(const ProcessRow& row, const CellWords& words) {
  if (!row.io_bytes_per_second) {
    return row.io ? std::wstring() : MissingCounter(row, words);
  }
  return *row.io_bytes_per_second == 0 ? std::wstring()
                                       : SizeText(*row.io_bytes_per_second, words.sizes);
}

[[nodiscard]] std::wstring UserText(const ProcessRow& row, const CellWords& words) {
  if (const std::wstring* user = snapshot::ShownUser(row)) {
    return *user;
  }
  return row.user && !*row.user ? Reason(row, row.user->error(), words) : std::wstring();
}

[[nodiscard]] std::wstring GuiObjectsText(const ProcessRow& row,
                                          std::uint32_t snapshot::GuiObjectCounts::* count,
                                          const CellWords& words) {
  if (!row.gui_objects) {
    return {};
  }
  const Result<snapshot::GuiObjectCounts>& counts = *row.gui_objects;
  return counts ? std::to_wstring((*counts).*count) : Reason(row, counts.error(), words);
}

// A value of the process list: blank for a pseudo row or a process that exited since, and the
// reason where the list could not read it.
template <typename T>
[[nodiscard]] std::wstring NumberText(const ProcessRow& row, const std::optional<T>& value,
                                      const CellWords& words) {
  return value ? std::to_wstring(*value) : MissingCounter(row, words);
}

[[nodiscard]] std::wstring OperationsText(const ProcessRow& row,
                                          std::uint64_t native::IoCounters::* count,
                                          const CellWords& words) {
  return row.io ? std::to_wstring((*row.io).*count) : MissingCounter(row, words);
}

[[nodiscard]] std::wstring BytesText(const ProcessRow& row,
                                     std::uint64_t native::IoCounters::* count,
                                     const CellWords& words) {
  return row.io ? SizeText((*row.io).*count, words.sizes) : MissingCounter(row, words);
}

// h:mm:ss.fff of 100 ns units.
[[nodiscard]] std::wstring DurationText(const ProcessRow& row,
                                        const std::optional<std::uint64_t>& time,
                                        const CellWords& words) {
  if (!time) {
    return MissingCounter(row, words);
  }
  constexpr std::uint64_t kPerMillisecond = 10'000;
  constexpr std::uint64_t kThousand = 1000;
  constexpr std::uint64_t kSixty = 60;
  const std::uint64_t ms = *time / kPerMillisecond;
  const std::uint64_t seconds = ms / kThousand;
  return std::format(L"{}:{:02}:{:02}.{:03}", seconds / (kSixty * kSixty),
                     seconds / kSixty % kSixty, seconds % kSixty, ms % kThousand);
}

// A requested column's value through `text`: blank until the next snapshot reads it, and the
// reason when its query failed.
template <typename T, typename ToText>
[[nodiscard]] std::wstring StateText(const ProcessRow& row, const std::optional<Result<T>>& value,
                                     const CellWords& words, ToText text) {
  if (!value) {
    return {};
  }
  return *value ? text(**value) : Reason(row, value->error(), words);
}

[[nodiscard]] std::wstring ProtectionText(native::ProtectionLevel level, const CellWords& words) {
  if (level == native::ProtectionLevel::kNone) {
    return {};
  }
  const auto index = static_cast<std::size_t>(level);
  return index < words.protections.size() ? words.protections.at(index)
                                          : std::to_wstring(static_cast<std::uint32_t>(level));
}

// A text of the file's version resource: blank until it was read, and the reason when the read, or
// that of the image path, failed.
[[nodiscard]] std::wstring VersionText(const ProcessRow& row, const enrich::FileFacts* file,
                                       std::wstring enrich::VersionFacts::* text,
                                       const CellWords& words) {
  if (file == nullptr || !file->version) {
    return row.image_path && !*row.image_path ? Reason(row, row.image_path->error(), words)
                                              : std::wstring();
  }
  return *file->version ? (**file->version).*text : Reason(row, file->version->error(), words);
}

[[nodiscard]] std::wstring MemoryPercentText(const ProcessRow& row, std::uint64_t physical_bytes,
                                             const CellWords& words) {
  constexpr double kPercent = 100.0;
  if (physical_bytes == 0) {
    return {};
  }
  if (!row.private_working_set) {
    return MissingCounter(row, words);
  }
  return TenthsText(kPercent * static_cast<double>(*row.private_working_set) /
                        static_cast<double>(physical_bytes),
                    words);
}

// How a column of a counters session shows a rate: the bytes per second of one unit, and the
// unit's pattern.
struct RateUnit {
  double bytes = 1;
  std::wstring CellWords::* pattern = nullptr;
};
constexpr RateUnit kMbps{.bytes = 1'000'000.0 / 8, .pattern = &CellWords::mbps};
constexpr RateUnit kMbPerSecond{.bytes = 1'048'576.0, .pattern = &CellWords::mb_per_second};

// `row`'s rate in `counted`, what a counters session with `status` counted, or why it has none.
template <typename Counts>
[[nodiscard]] std::wstring CountedRateText(const ProcessRow& row, services::CounterStatus status,
                                           const snapshot::ProcessActivity<Counts>* counted,
                                           const RateUnit& unit, const CellWords& words) {
  if (row.kind == RowKind::kIdle || row.kind == RowKind::kInterrupts) {
    return {};
  }
  switch (services::CounterCellOf(status)) {
    case services::CounterCell::kBlank:
      return {};
    case services::CounterCell::kAdministrator:
      return words.counters_administrator;
    case services::CounterCell::kUnavailable:
      return words.counters_unavailable;
    case services::CounterCell::kCounts:
      break;
  }
  const std::optional<std::uint64_t> rate =
      counted != nullptr ? counted->RateOf(row.key) : std::nullopt;
  const std::wstring number = TenthsText(static_cast<double>(rate.value_or(0)) / unit.bytes, words);
  return number.empty() ? number : Filled(words.*unit.pattern, number);
}

[[nodiscard]] std::wstring Joined(const std::vector<std::wstring>& names) {
  std::wstring text;
  for (const std::wstring& name : names) {
    text.append(text.empty() ? L"" : L", ").append(name);
  }
  return text;
}

}  // namespace

std::wstring TimeOfDayText(std::chrono::system_clock::time_point time) {
  // FILETIME counts 100 ns intervals from 1601-01-01; system_clock counts from 1970-01-01.
  constexpr std::int64_t kFrom1601 = 116444736000000000;
  constexpr unsigned kHighShift = 32;
  constexpr std::uint64_t kLowMask = 0xFFFFFFFFU;
  constexpr std::intmax_t kTicksPerSecond = 10'000'000;
  using Ticks = std::chrono::duration<std::int64_t, std::ratio<1, kTicksPerSecond>>;
  const auto ticks = static_cast<std::uint64_t>(
      std::chrono::duration_cast<Ticks>(time.time_since_epoch()).count() + kFrom1601);
  const FILETIME file{.dwLowDateTime = static_cast<DWORD>(ticks & kLowMask),
                      .dwHighDateTime = static_cast<DWORD>(ticks >> kHighShift)};
  SYSTEMTIME utc{};
  SYSTEMTIME local{};
  if (FileTimeToSystemTime(&file, &utc) == FALSE ||
      SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local) == FALSE) {
    return {};
  }
  return std::format(L"{:02}:{:02}:{:02}", local.wHour, local.wMinute, local.wSecond);
}

services::VerdictWords LoadVerdicts() {
  // A word that is missing shows as nothing; UiStringsTest loads every one.
  return services::LoadVerdictWords().value_or(services::VerdictWords{});
}

SizeWords SizeWords::Load() {
  return {.kib = Text(IDS_CELL_KIB), .mib = Text(IDS_CELL_MIB), .gib = Text(IDS_CELL_GIB)};
}

std::wstring SizeText(std::uint64_t bytes, const SizeWords& words) {
  if (bytes < kMib) {
    return Filled(words.kib, std::to_wstring((bytes + kKib - 1) / kKib));
  }
  const bool mib = bytes < kGib;
  return Filled(
      mib ? words.mib : words.gib,
      std::format(L"{:.1f}", static_cast<double>(bytes) / static_cast<double>(mib ? kMib : kGib)));
}

CellWords CellWords::Load() {
  CellWords words{
      .names = {.idle = Text(IDS_PSEUDO_IDLE), .interrupts = Text(IDS_PSEUDO_INTERRUPTS)},
      .access_denied = Text(IDS_CELL_ACCESS_DENIED),
      .exited = Text(IDS_CELL_EXITED),
      .other_session = Text(IDS_CELL_OTHER_SESSION),
      .unavailable = Text(IDS_CELL_UNAVAILABLE),
      .failed = Text(IDS_CELL_FAILED),
      .below_tenth = Text(IDS_CELL_BELOW_TENTH),
      .sizes = SizeWords::Load(),
      .yes = Text(IDS_CELL_YES),
      .state_unknown = Text(IDS_STATE_UNKNOWN),
      .categories = {},
      .protections = {},
      .verdict = LoadVerdicts(),
      .signatures_off = Text(IDS_SIGNATURES_OFF),
      .signature_checking = Text(IDS_SIGNATURE_CHECKING),
      .signature_stopped = Text(IDS_SIGNATURE_STOPPED),
      .file_unread = Text(IDS_FILE_UNREAD),
      .packed_rules = {},
      .mbps = Text(IDS_CELL_MBPS),
      .mb_per_second = Text(IDS_CELL_MB_PER_SECOND),
      .counters_administrator = Text(IDS_ENDPOINT_ADMINISTRATOR),
      .counters_unavailable = Text(IDS_ENDPOINT_UNAVAILABLE)};
  for (int id = IDS_STATE_EXITING; std::wstring& word : words.categories) {
    word = Text(id++);
  }
  for (int id = IDS_PACKED_SECTION_NAME; std::wstring& word : words.packed_rules) {
    word = Text(id++);
  }
  for (int id = IDS_PROTECTION_WINTCB_LIGHT; std::wstring& word : words.protections) {
    word = Text(id++);
  }
  return words;
}

std::wstring CellText(const ProcessRow& row, ProcessColumn column, const CellWords& words,
                      const ProcessCellSource& source) {
  const enrich::FileFacts* file = source.file;
  switch (column) {
    case ProcessColumn::kName:
      return snapshot::ShownName(row, words.names);
    case ProcessColumn::kPid:
      return row.kind == RowKind::kInterrupts ? std::wstring() : std::to_wstring(row.key.pid);
    case ProcessColumn::kCpu:
      return CpuText(row, words);
    case ProcessColumn::kPrivateBytes:
      return MemoryText(row, row.private_bytes, words);
    case ProcessColumn::kWorkingSet:
      return MemoryText(row, row.working_set, words);
    case ProcessColumn::kIo:
      return IoText(row, words);
    case ProcessColumn::kUser:
      return UserText(row, words);
    case ProcessColumn::kGdiObjects:
      return GuiObjectsText(row, &snapshot::GuiObjectCounts::gdi, words);
    case ProcessColumn::kUserObjects:
      return GuiObjectsText(row, &snapshot::GuiObjectCounts::user, words);
    case ProcessColumn::kDescription:
      return VersionText(row, file, &enrich::VersionFacts::description, words);
    case ProcessColumn::kCompany:
      return VersionText(row, file, &enrich::VersionFacts::company, words);
    case ProcessColumn::kVersion:
      return VersionText(row, file, &enrich::VersionFacts::file_version, words);
    case ProcessColumn::kSigner:
      return file != nullptr && file->signature
                 ? services::SignerText(*file->signature, words.verdict)
                 : std::wstring();
    case ProcessColumn::kImagePath:
      return StateText(row, row.image_path, words, [](const std::wstring& path) { return path; });
    case ProcessColumn::kStartTime:
      return services::LocalTimeText(row.key.create_time);
    case ProcessColumn::kParentPid:
      return row.kind == RowKind::kProcess ? std::to_wstring(row.parent_pid) : std::wstring();
    case ProcessColumn::kThreads:
      return row.kind == RowKind::kProcess || row.kind == RowKind::kSystem
                 ? std::to_wstring(row.thread_count)
                 : std::wstring();
    case ProcessColumn::kHandles:
      return NumberText(row, row.handle_count, words);
    case ProcessColumn::kSession:
      return NumberText(row, row.session_id, words);
    case ProcessColumn::kBasePriority:
      return NumberText(row, row.base_priority, words);
    case ProcessColumn::kKernelTime:
      return DurationText(row, row.kernel_time, words);
    case ProcessColumn::kUserTime:
      return DurationText(row, row.user_time, words);
    case ProcessColumn::kPageFaults:
      return NumberText(row, row.page_faults, words);
    case ProcessColumn::kPeakWorkingSet:
      return MemoryText(row, row.peak_working_set, words);
    case ProcessColumn::kPrivateWorkingSet:
      return MemoryText(row, row.private_working_set, words);
    case ProcessColumn::kVirtualSize:
      return MemoryText(row, row.virtual_size, words);
    case ProcessColumn::kReadOperations:
      return OperationsText(row, &native::IoCounters::read_operations, words);
    case ProcessColumn::kWriteOperations:
      return OperationsText(row, &native::IoCounters::write_operations, words);
    case ProcessColumn::kOtherOperations:
      return OperationsText(row, &native::IoCounters::other_operations, words);
    case ProcessColumn::kReadBytes:
      return BytesText(row, &native::IoCounters::read_bytes, words);
    case ProcessColumn::kWriteBytes:
      return BytesText(row, &native::IoCounters::write_bytes, words);
    case ProcessColumn::kOtherBytes:
      return BytesText(row, &native::IoCounters::other_bytes, words);
    case ProcessColumn::kJob:
      return StateText(row, row.in_job, words,
                       [&words](bool in_job) { return in_job ? words.yes : std::wstring(); });
    case ProcessColumn::kPackage:
      return StateText(row, row.package, words, [](const std::wstring& name) { return name; });
    case ProcessColumn::kProtection:
      return StateText(row, row.protection, words, [&words](native::ProtectionLevel level) {
        return ProtectionText(level, words);
      });
    case ProcessColumn::kServices:
      return StateText(row, row.services, words, &Joined);
    case ProcessColumn::kSuspended:
      if (!row.suspended) {
        return row.kind == RowKind::kProcess ? words.unavailable : std::wstring();
      }
      return *row.suspended ? words.yes : std::wstring();
    case ProcessColumn::kMemoryPercent:
      return MemoryPercentText(row, source.physical_bytes, words);
    case ProcessColumn::kNetwork:
      return CountedRateText(row, source.traffic_status, source.traffic, kMbps, words);
    case ProcessColumn::kDisk:
      return CountedRateText(row, source.disk_status, source.disk, kMbPerSecond, words);
  }
  return {};
}

std::wstring CategoryWord(snapshot::HighlightCategory category, const CellWords& words) {
  return category == snapshot::HighlightCategory::kNone
             ? std::wstring()
             : words.categories.at(static_cast<std::size_t>(category) - 1);
}

std::wstring PackedText(const enrich::PackedSign& sign, const CellWords& words) {
  return Filled(words.packed_rules.at(static_cast<std::size_t>(sign.rule)), sign.section);
}

std::wstring StateReason(const ProcessRow& row, const snapshot::HighlightPalette& highlights,
                         const CellWords& words, const Result<bool>* dot_net,
                         const enrich::FileFacts* file) {
  const Error* error = snapshot::ClassifyError(row, highlights, dot_net, file);
  return error != nullptr ? Filled(words.state_unknown, Reason(row, *error, words))
                          : std::wstring();
}

}  // namespace qi::ui
