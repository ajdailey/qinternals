#include "sort_values.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include "qi/native/text.h"

namespace qi::snapshot {
namespace {

template <typename T>
[[nodiscard]] SortValue ValueOf(const std::optional<T>& value) {
  if constexpr (std::is_same_v<T, double>) {
    return value ? SortValue(*value) : SortValue();
  } else if constexpr (std::is_signed_v<T>) {
    return value ? SortValue(std::int64_t{*value}) : SortValue();
  } else {
    return value ? SortValue(std::uint64_t{*value}) : SortValue();
  }
}

// A text that is empty sorts as no value: last.
[[nodiscard]] SortValue TextValue(const std::optional<Result<std::wstring>>& text) {
  return text && *text && !(*text)->empty() ? SortValue(std::wstring_view(**text)) : SortValue();
}

[[nodiscard]] SortValue IoValue(const ProcessRow& row, std::uint64_t native::IoCounters::* count) {
  return row.io ? SortValue((*row.io).*count) : SortValue();
}

// Once the table's rates are known a rate of 0 and no counts both show blank: they sort as 0, below
// every counted rate.
template <typename Counts>
[[nodiscard]] SortValue RateValue(const ProcessRow& row, const ProcessActivity<Counts>* counted) {
  const std::optional<std::uint64_t> rate = CountedRateOf(row, counted);
  return counted != nullptr && counted->rates_known ? SortValue(rate.value_or(0)) : ValueOf(rate);
}

// A row of the pseudo rows has no process behind these.
[[nodiscard]] SortValue ProcessValue(const ProcessRow& row, std::uint64_t value) {
  return IsPseudo(row) ? SortValue() : SortValue(value);
}

[[nodiscard]] SortValue VersionValue(const enrich::FileFacts* file,
                                     std::wstring enrich::VersionFacts::* text) {
  if (file == nullptr || !file->version || !*file->version) {
    return {};
  }
  const std::wstring& value = (**file->version).*text;
  return value.empty() ? SortValue() : SortValue(std::wstring_view(value));
}

// A number sorts before a text.
[[nodiscard]] SortValue SignerValue(const enrich::FileFacts* file) {
  if (file == nullptr || !file->signature) {
    return {};
  }
  const enrich::Signature& signature = *file->signature;
  return enrich::SignerKnown(signature) ? SortValue(std::wstring_view(signature.signer))
                                        : SortValue(static_cast<std::uint64_t>(signature.verdict));
}

}  // namespace

SortValue SortValueOf(const ProcessRow& row, ProcessColumn column, const SortInputs& inputs) {
  const enrich::FileFacts* file = inputs.file;
  switch (column) {
    case ProcessColumn::kName:
      return inputs.names != nullptr ? SortValue(std::wstring_view(ShownName(row, *inputs.names)))
                                     : SortValue();
    case ProcessColumn::kPid:
      // Interrupts shows no PID: its key's is synthetic.
      return row.kind == RowKind::kInterrupts ? SortValue() : std::uint64_t{row.key.pid};
    case ProcessColumn::kCpu:
      return ValueOf(row.cpu_percent);
    case ProcessColumn::kPrivateBytes:
      return ValueOf(row.private_bytes);
    case ProcessColumn::kWorkingSet:
      return ValueOf(row.working_set);
    case ProcessColumn::kIo:
      return ValueOf(row.io_bytes_per_second);
    case ProcessColumn::kUser: {
      const std::wstring* user = ShownUser(row);
      return user != nullptr ? SortValue(std::wstring_view(*user)) : SortValue();
    }
    case ProcessColumn::kGdiObjects:
      return row.gui_objects && *row.gui_objects ? SortValue(std::uint64_t{(**row.gui_objects).gdi})
                                                 : SortValue();
    case ProcessColumn::kUserObjects:
      return row.gui_objects && *row.gui_objects
                 ? SortValue(std::uint64_t{(**row.gui_objects).user})
                 : SortValue();
    case ProcessColumn::kDescription:
      return VersionValue(file, &enrich::VersionFacts::description);
    case ProcessColumn::kCompany:
      return VersionValue(file, &enrich::VersionFacts::company);
    case ProcessColumn::kVersion:
      return VersionValue(file, &enrich::VersionFacts::file_version);
    case ProcessColumn::kSigner:
      return SignerValue(file);
    case ProcessColumn::kImagePath:
      return TextValue(row.image_path);
    case ProcessColumn::kStartTime:
      return row.key.create_time != 0 ? SortValue(row.key.create_time) : SortValue();
    case ProcessColumn::kParentPid:
      return row.kind == RowKind::kProcess ? SortValue(std::uint64_t{row.parent_pid}) : SortValue();
    case ProcessColumn::kThreads:
      return ProcessValue(row, row.thread_count);
    case ProcessColumn::kHandles:
      return ValueOf(row.handle_count);
    case ProcessColumn::kSession:
      return ValueOf(row.session_id);
    case ProcessColumn::kBasePriority:
      return ValueOf(row.base_priority);
    case ProcessColumn::kKernelTime:
      return ValueOf(row.kernel_time);
    case ProcessColumn::kUserTime:
      return ValueOf(row.user_time);
    case ProcessColumn::kPageFaults:
      return ValueOf(row.page_faults);
    case ProcessColumn::kPeakWorkingSet:
      return ValueOf(row.peak_working_set);
    case ProcessColumn::kPrivateWorkingSet:
      return ValueOf(row.private_working_set);
    case ProcessColumn::kVirtualSize:
      return ValueOf(row.virtual_size);
    case ProcessColumn::kReadOperations:
      return IoValue(row, &native::IoCounters::read_operations);
    case ProcessColumn::kWriteOperations:
      return IoValue(row, &native::IoCounters::write_operations);
    case ProcessColumn::kOtherOperations:
      return IoValue(row, &native::IoCounters::other_operations);
    case ProcessColumn::kReadBytes:
      return IoValue(row, &native::IoCounters::read_bytes);
    case ProcessColumn::kWriteBytes:
      return IoValue(row, &native::IoCounters::write_bytes);
    case ProcessColumn::kOtherBytes:
      return IoValue(row, &native::IoCounters::other_bytes);
    case ProcessColumn::kJob:
      return row.in_job && *row.in_job ? SortValue(std::uint64_t{**row.in_job ? 1U : 0U})
                                       : SortValue();
    case ProcessColumn::kPackage:
      return TextValue(row.package);
    case ProcessColumn::kProtection:
      return row.protection && *row.protection && **row.protection != native::ProtectionLevel::kNone
                 ? SortValue(static_cast<std::uint64_t>(**row.protection))
                 : SortValue();
    case ProcessColumn::kServices:
      // By the first name: the cell lists them in order.
      return row.services && *row.services && !(*row.services)->empty()
                 ? SortValue(std::wstring_view((*row.services)->front()))
                 : SortValue();
    case ProcessColumn::kSuspended:
      return row.suspended ? SortValue(std::uint64_t{*row.suspended ? 1U : 0U}) : SortValue();
    case ProcessColumn::kMemoryPercent:
      return ValueOf(row.private_working_set);
    case ProcessColumn::kNetwork:
      return RateValue(row, inputs.traffic);
    case ProcessColumn::kDisk:
      return RateValue(row, inputs.disk);
  }
  return {};
}

std::weak_ordering CompareSortValues(const SortValue& a, const SortValue& b) {
  const auto* text = std::get_if<std::wstring_view>(&a);
  const auto* other = std::get_if<std::wstring_view>(&b);
  if (text != nullptr && other != nullptr) {
    return native::CompareIgnoringCase(*text, *other);
  }
  return a < b ? std::weak_ordering::less
               : (b < a ? std::weak_ordering::greater : std::weak_ordering::equivalent);
}

}  // namespace qi::snapshot
