#include "qi/cli/capture_output.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "format_text.h"
#include "qi/cli/cli_resource_ids.h"
#include "qi/common/expected.h"
#include "qi/controllers/capture_controller.h"
#include "qi/services/capture_service.h"

namespace qi::cli {
namespace {

using detail::FormatText;

constexpr std::uint32_t kErrorFileNotFound = 2;
constexpr std::uint32_t kErrorPathNotFound = 3;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorHandleDiskFull = 39;
constexpr std::uint32_t kErrorDiskFull = 112;

[[nodiscard]] std::int64_t Seconds(const services::CaptureUpdate& capture) {
  return std::chrono::duration_cast<std::chrono::seconds>(capture.elapsed).count();
}

// What is wrong with the -o file and what to do, for a failure the user can put right; else null.
[[nodiscard]] const std::wstring* FileProblem(std::uint32_t code, const CaptureTexts& texts) {
  switch (code) {
    case kErrorPathNotFound:
      return &texts.no_folder;
    case services::kErrorFileReadOnly:
      return &texts.read_only;
    case services::kErrorSharingViolation:
      return &texts.in_use;
    case kErrorAccessDenied:
      return &texts.access_denied;
    case kErrorHandleDiskFull:
    case kErrorDiskFull:
      return &texts.disk_full;
    default:
      return nullptr;
  }
}

// FileProblem for the --load file.
[[nodiscard]] const std::wstring* LoadProblem(std::uint32_t code, const CaptureTexts& texts) {
  switch (code) {
    case services::kErrorBadFormat:
      return &texts.not_capture;
    case services::kErrorUnknownRevision:
      return &texts.other_version;
    case services::kErrorFileCorrupt:
      return &texts.damaged;
    case services::kErrorFileTooLarge:
      return &texts.too_large;
    case services::kErrorOutOfMemory:
      return &texts.no_memory;
    case kErrorFileNotFound:
    case kErrorPathNotFound:
      return &texts.no_file;
    case services::kErrorSharingViolation:
      return &texts.load_in_use;
    case kErrorAccessDenied:
      return &texts.load_denied;
    default:
      return nullptr;
  }
}

[[nodiscard]] std::wstring Events(std::uint64_t count, const CaptureTexts& texts) {
  return count == 1 ? texts.event : FormatText(texts.events, count);
}

}  // namespace

Result<CaptureTexts> LoadCaptureTexts() {
  CaptureTexts texts;
  const auto load = &detail::LoadText;
  Result<void> loaded =
      load(IDS_CAPTURE_RECORDING, texts.recording)
          .and_then([&] { return load(IDS_CAPTURE_RECORDING_FOR, texts.recording_for); })
          .and_then([&] { return load(IDS_CAPTURE_RECORDING_FOR_ONE, texts.recording_for_one); })
          .and_then([&] { return load(IDS_CAPTURE_COSTLY, texts.costly_unavailable); })
          .and_then([&] { return load(IDS_CAPTURE_EVENTS, texts.events); })
          .and_then([&] { return load(IDS_CAPTURE_EVENT, texts.event); })
          .and_then([&] { return load(IDS_CAPTURE_PROGRESS, texts.progress); })
          .and_then([&] { return load(IDS_CAPTURE_COUNTS, texts.counts); })
          .and_then([&] { return load(IDS_CAPTURE_DISCARDED, texts.discarded); })
          .and_then([&] { return load(IDS_CAPTURE_DISCARDED_ONE, texts.discarded_one); })
          .and_then([&] { return load(IDS_CAPTURE_LOSSES, texts.losses); })
          .and_then([&] { return load(IDS_CAPTURE_LOST_DROPPED, texts.dropped); })
          .and_then([&] { return load(IDS_CAPTURE_LOST_UNREADABLE, texts.unreadable); })
          .and_then([&] { return load(IDS_CAPTURE_LOST_EVENTS, texts.events_lost); })
          .and_then([&] { return load(IDS_CAPTURE_LOST_BUFFERS, texts.buffers_lost); })
          .and_then([&] { return load(IDS_CAPTURE_ENDED, texts.ended); })
          .and_then([&] { return load(IDS_CAPTURE_INCOMPLETE, texts.incomplete); })
          .and_then([&] { return load(IDS_CAPTURE_WRITING, texts.writing); })
          .and_then([&] { return load(IDS_CAPTURE_WRITTEN, texts.written); })
          .and_then([&] { return load(IDS_CAPTURE_WRITTEN_ONE, texts.written_one); })
          .and_then([&] { return load(IDS_CAPTURE_KEPT, texts.kept); })
          .and_then([&] { return load(IDS_CAPTURE_EXPORT_FAILED, texts.export_failed); })
          .and_then([&] { return load(IDS_CAPTURE_NOT_WRITTEN, texts.not_written); })
          .and_then([&] { return load(IDS_CAPTURE_CANCEL_HINT, texts.cancel_hint); })
          .and_then([&] { return load(IDS_CAPTURE_CANCELED, texts.canceled); })
          .and_then([&] { return load(IDS_CAPTURE_FAILED, texts.failed); })
          .and_then([&] { return load(IDS_CAPTURE_STOP_FAILED, texts.stop_failed); })
          .and_then([&] { return load(IDS_CAPTURE_ADMINISTRATOR, texts.administrator); })
          .and_then([&] { return load(IDS_CAPTURE_FOLDER, texts.folder); })
          .and_then([&] { return load(IDS_CAPTURE_FILE_REFUSED, texts.file_refused); })
          .and_then([&] { return load(IDS_CAPTURE_NO_FOLDER, texts.no_folder); })
          .and_then([&] { return load(IDS_CAPTURE_READ_ONLY, texts.read_only); })
          .and_then([&] { return load(IDS_CAPTURE_IN_USE, texts.in_use); })
          .and_then([&] { return load(IDS_CAPTURE_ACCESS_DENIED, texts.access_denied); })
          .and_then([&] { return load(IDS_CAPTURE_DISK_FULL, texts.disk_full); })
          .and_then([&] { return load(IDS_CAPTURE_HELD, texts.held); })
          .and_then([&] { return load(IDS_CAPTURE_READING, texts.reading); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_FAILED, texts.load_failed); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_CANCELED, texts.load_canceled); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_FORMAT, texts.not_capture); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_VERSION, texts.other_version); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_DAMAGED, texts.damaged); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_TOO_LARGE, texts.too_large); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_MEMORY, texts.no_memory); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_NO_FILE, texts.no_file); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_IN_USE, texts.load_in_use); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_ACCESS_DENIED, texts.load_denied); })
          .and_then([&] { return load(IDS_CAPTURE_LOAD_ELEVATED, texts.load_elevated); })
          .and_then([&] { return load(IDS_CAPTURE_NO_SPACE, texts.no_space); });
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  return texts;
}

bool LostAny(const services::CaptureLosses& losses) noexcept {
  return losses != services::CaptureLosses{};
}

std::wstring CaptureStarted(std::uint32_t seconds, const CaptureTexts& texts) {
  switch (seconds) {
    case 0:
      return texts.recording;
    case 1:
      return texts.recording_for_one;
    default:
      return FormatText(texts.recording_for, seconds);
  }
}

std::wstring CaptureProgress(const services::CaptureUpdate& capture, const CaptureTexts& texts) {
  const services::CaptureLosses& losses = capture.losses;
  return FormatText(texts.progress, Seconds(capture), Events(capture.events, texts),
                    losses.dropped + losses.unreadable + losses.events_lost);
}

std::wstring CaptureCounts(const services::CaptureUpdate& capture, const CaptureTexts& texts) {
  return FormatText(texts.counts, Seconds(capture), Events(capture.events, texts));
}

std::wstring CaptureDiscarded(const services::CaptureUpdate& capture, const CaptureTexts& texts) {
  return capture.discarded == 1 ? texts.discarded_one
                                : FormatText(texts.discarded, capture.discarded);
}

std::wstring CaptureWritten(std::uint64_t rows, std::wstring_view path, const CaptureTexts& texts) {
  return rows == 1 ? FormatText(texts.written_one, path) : FormatText(texts.written, rows, path);
}

std::wstring CaptureLossLine(const services::CaptureLosses& losses, const CaptureTexts& texts) {
  std::wstring reasons;
  const auto add = [&reasons](const std::wstring& reason) {
    reasons += (reasons.empty() ? L"" : L", ") + reason;
  };
  if (losses.dropped != 0) {
    add(FormatText(texts.dropped, losses.dropped));
  }
  if (losses.unreadable != 0) {
    add(FormatText(texts.unreadable, losses.unreadable));
  }
  if (losses.events_lost != 0) {
    add(FormatText(texts.events_lost, losses.events_lost));
  } else if (losses.buffers_lost != 0) {
    add(texts.buffers_lost);
  }
  return FormatText(texts.losses, reasons);
}

std::wstring CaptureStartFailure(const controllers::CaptureFailure& failure, bool file_refused,
                                 std::wstring_view path, const CaptureTexts& texts) {
  switch (failure.code) {
    case services::kErrorElevationRequired:
      return texts.administrator;
    case services::kErrorDirectoryNotSupported:
      return CaptureLine(texts.folder, path);
    default:
      break;
  }
  const std::wstring* problem = file_refused ? FileProblem(failure.code, texts) : nullptr;
  return problem != nullptr
             ? CaptureLine(texts.file_refused, path, FormatText(*problem, failure.code))
             : CaptureLine(texts.failed, failure.text);
}

std::wstring CaptureExportFailure(const controllers::CaptureFailure& failure,
                                  std::wstring_view path, const CaptureTexts& texts) {
  if (failure.code == services::kErrorDirectoryNotSupported) {
    return CaptureLine(texts.folder, path);
  }
  if (failure.code == services::kErrorFileTooLarge) {
    return CaptureLine(texts.export_failed, path, FormatText(texts.no_space, failure.text));
  }
  const std::wstring* problem = FileProblem(failure.code, texts);
  return CaptureLine(texts.export_failed, path,
                     problem != nullptr ? FormatText(*problem, failure.code) : failure.text);
}

std::wstring CaptureLoadFailure(const controllers::CaptureFailure& failure, std::wstring_view path,
                                const CaptureTexts& texts) {
  const std::wstring* problem = LoadProblem(failure.code, texts);
  return CaptureLine(texts.load_failed, path,
                     problem != nullptr ? FormatText(*problem, failure.code) : failure.text);
}

std::wstring CaptureLine(const std::wstring& pattern, std::wstring_view first,
                         std::wstring_view second) {
  return FormatText(pattern, first, second);
}

}  // namespace qi::cli
