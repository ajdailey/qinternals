#include "capture_file.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/capture/capture.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event_store.h"
#include "qi/capture/losses.h"
#include "qi/capture/qic_writer.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/file_extension.h"
#include "qi/common/log_sink.h"
#include "qi/common/version.h"
#include "qi/native/files.h"
#include "qi/native/replacing_file.h"
#include "qi/native/system_info.h"
#include "qi/native/windows_build.h"
#include "qi/paths/path_map.h"
#include "qi/services/capture_service.h"

namespace qi::services::detail {
namespace {

using capture::CaptureArchitecture;
using capture::FilterOperations;
using std::chrono::milliseconds;

[[nodiscard]] CaptureArchitecture OsArchitecture() {
  const Result<native::Machine> machine = native::QueryOsMachine();
  if (machine && *machine == native::Machine::kX64) {
    return CaptureArchitecture::kX64;
  }
  return machine && *machine == native::Machine::kArm64 ? CaptureArchitecture::kArm64
                                                        : CaptureArchitecture::kOther;
}

// The names in a capture file.
class FileNames final : public paths::DeviceSource {
 public:
  explicit FileNames(const capture::PathNames& names)
      : table_{.drives = {},
               .windows_directory = names.windows_directory,
               .user_sid = names.user_sid} {
    for (const capture::DriveName& drive : names.drives) {
      table_.drives.push_back({.letter = drive.letter, .target = drive.device});
    }
  }

  [[nodiscard]] paths::DeviceTable Read() override { return table_; }

 private:
  paths::DeviceTable table_;
};

template <typename File>
[[nodiscard]] Result<ExportedFile> Exported(Result<File> file) {
  if (!file) {
    return std::unexpected(file.error());
  }
  return ExportedFile{.rows = file->rows, .path = std::move(file->path), .held = file->held};
}

// Whether writing the rows to another file would help after `error`, one of a file.
[[nodiscard]] bool IsLost(const Error& error) noexcept {
  constexpr std::uint32_t kQuotaExceeded = 1295;  // ERROR_DISK_QUOTA_EXCEEDED
  constexpr std::uint32_t kHandleDiskFull = 39;   // ERROR_HANDLE_DISK_FULL
  constexpr std::uint32_t kDiskFull = 112;        // ERROR_DISK_FULL
  // kErrorFileTooLarge: the space CsvExporter leaves free, or the volume's limit on a file.
  return error.code() != kErrorCancelled && error.code() != kHandleDiskFull &&
         error.code() != kDiskFull && error.code() != kQuotaExceeded &&
         error.code() != kErrorFileTooLarge;
}

// How a file is written: the rows, where to, and who asks.
struct Saving {
  const capture::StoreView* rows = nullptr;
  const std::wstring* path = nullptr;
  const native::ReplacingOptions* options = nullptr;
  const std::stop_token* stop = nullptr;
  const std::function<void(std::uint64_t written, std::uint64_t total)>* progress = nullptr;
};

template <typename Writer>
[[nodiscard]] Result<ExportedFile> WriteNew(const Writer& writer, const Saving& saving) {
  Result<native::ReplacingFile> file = native::ReplacingFile::Create(*saving.path, *saving.options);
  if (!file) {
    return std::unexpected(file.error());
  }
  return Exported(writer.Write(*saving.rows, *std::move(file), *saving.stop, *saving.progress));
}

// Writes with `writer`, a CsvExporter or a QicWriter, as SaveCapture describes.
template <typename Writer>
[[nodiscard]] Result<ExportedFile> WriteWith(const Writer& writer, const Saving& saving,
                                             std::optional<native::ReplacingFile> reserved) {
  if (!reserved) {
    return WriteNew(writer, saving);
  }
  const std::shared_ptr<const bool> file_failed = reserved->failed();
  Result<ExportedFile> held =
      Exported(writer.Write(*saving.rows, *std::move(reserved), *saving.stop, *saving.progress));
  // An error of the rows or of the compressor would come again.
  if (held || !*file_failed || !IsLost(held.error())) {
    return held;
  }
  const std::wstring first = held.error().ToString();
  if (saving.options->log != nullptr) {
    saving.options->log->Write(
        LogLevel::kWarn, L"capture",
        L"the file made at the start failed, a new one is written: " + first);
  }
  Result<ExportedFile> again = WriteNew(writer, saving);
  if (again || !IsLost(again.error())) {
    return again;
  }
  constexpr std::uint32_t kWriteFault = 29;  // ERROR_WRITE_FAULT
  return std::unexpected(Error::Win32(
      kWriteFault,
      std::format(L"{}; the file made at the start: {}", again.error().ToString(), first)));
}

}  // namespace

capture::CaptureFacts FactsOf(const capture::CaptureView& view,
                              const capture::CaptureOptions& options, milliseconds elapsed) {
  capture::CaptureFacts facts{
      .clock = view.clock,
      .stacks = options.stacks,
      .filter = view.filter.on                    ? FilterOperations::kOn
                : view.filter.unavailable.empty() ? FilterOperations::kOff
                                                  : FilterOperations::kUnavailable,
      .buffer_kib = options.buffer_kib,
      .minimum_buffers = options.minimum_buffers,
      .maximum_buffers = options.maximum_buffers,
      .flush_seconds = static_cast<std::uint32_t>(options.flush_timer.count()),
      .losses = view.losses,
      .elapsed_ms = static_cast<std::uint64_t>(std::max(elapsed, milliseconds{0}).count()),
      .complete = view.complete,
      .ended = view.ended,
      .reason = view.reason,
      .filter_reason = view.filter.unavailable};
  // The view's own count is newer than the losses, read once a second.
  facts.losses.dropped = std::max(view.dropped, view.losses.dropped);
  return facts;
}

CaptureLosses LossesOf(const capture::LossCounts& counts) noexcept {
  return {.dropped = counts.dropped,
          .unreadable = counts.decode_failed + counts.oversized + counts.decoder_threw,
          .events_lost = counts.events_lost,
          .buffers_lost = counts.buffers_lost};
}

CaptureUpdate UpdateOf(const capture::LoadedCapture& loaded) {
  const capture::CaptureFacts& facts = loaded.facts;
  return {.status = CaptureStatus::kStopped,
          .events = loaded.events,
          .discarded = loaded.rows.discarded(),
          .losses = LossesOf(facts.losses),
          .elapsed = milliseconds(facts.elapsed_ms),
          .costly = facts.filter == FilterOperations::kOn    ? CostlyRows::kOn
                    : facts.filter == FilterOperations::kOff ? CostlyRows::kOff
                                                             : CostlyRows::kUnavailable,
          .costly_reason = facts.filter_reason,
          .reason = facts.reason,
          .ended = facts.ended,
          .complete = facts.complete};
}

PathText PathTextOf(const capture::PathNames& names) {
  const auto map = std::make_shared<const paths::PathMap>(std::make_unique<FileNames>(names));
  return [map](std::wstring_view nt_path) { return map->ToDisplay(nt_path); };
}

Result<std::optional<ReservedFile>> ReserveFile(const std::wstring& path,
                                                const native::ReplacingOptions& options) {
  if (path.empty()) {
    return std::nullopt;
  }
  // Before the create, which takes the folder of the path: a folder can end in a separator.
  const Result<native::PathKind> kind = native::QueryPathKind(path);
  if (kind && *kind == native::PathKind::kDirectory) {
    return std::unexpected(Error::Win32(kErrorDirectoryNotSupported, path));
  }
  Result<native::ReplacingFile> file = native::ReplacingFile::Create(path, options);
  if (!file) {
    return std::unexpected(file.error());
  }
  if (const Result<void> replaceable = file->CheckTarget(); !replaceable) {
    return std::unexpected(replaceable.error());
  }
  return ReservedFile{.path = path, .file = *std::move(file)};
}

Result<ExportedFile> SaveCapture(
    const SavedCapture& saved, const std::wstring& path,
    std::optional<native::ReplacingFile> reserved, const native::ReplacingOptions& options,
    const std::stop_token& stop,
    const std::function<void(std::uint64_t written, std::uint64_t total)>& progress) {
  capture::CaptureFacts facts = saved.facts;
  if (!saved.loaded) {
    facts.windows = native::QueryWindowsBuild().value_or(native::WindowsBuild{});
    facts.architecture = OsArchitecture();
    facts.offset_minutes = native::LocalTimeAt(facts.clock.system_time).offset_minutes;
  }
  const Saving saving{.rows = &saved.rows,
                      .path = &path,
                      .options = &options,
                      .stop = &stop,
                      .progress = &progress};
  if (HasExtension(path, L".qic")) {
    facts.writer = kVersionParts;
    return WriteWith(capture::QicWriter(std::move(facts), saved.names, options.log), saving,
                     std::move(reserved));
  }
  return WriteWith(
      capture::CsvExporter({.clock = facts.clock,
                            .offset_minutes = facts.offset_minutes,
                            .stacks = facts.stacks,
                            .path_text = saved.path_text},
                           options.log,
                           saved.loaded ? std::optional(capture::CsvSpaceLimits{}) : std::nullopt),
      saving, std::move(reserved));
}

}  // namespace qi::services::detail
