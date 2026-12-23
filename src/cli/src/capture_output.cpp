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

[[nodiscard]] std::int64_t Seconds(const services::CaptureUpdate& capture) {
  return std::chrono::duration_cast<std::chrono::seconds>(capture.elapsed).count();
}

}  // namespace

Result<CaptureTexts> LoadCaptureTexts() {
  CaptureTexts texts;
  const auto load = &detail::LoadText;
  Result<void> loaded =
      load(IDS_CAPTURE_RECORDING, texts.recording)
          .and_then([&] { return load(IDS_CAPTURE_RECORDING_FOR, texts.recording_for); })
          .and_then([&] { return load(IDS_CAPTURE_COSTLY, texts.costly_unavailable); })
          .and_then([&] { return load(IDS_CAPTURE_PROGRESS, texts.progress); })
          .and_then([&] { return load(IDS_CAPTURE_COUNTS, texts.counts); })
          .and_then([&] { return load(IDS_CAPTURE_DISCARDED, texts.discarded); })
          .and_then([&] { return load(IDS_CAPTURE_LOSSES, texts.losses); })
          .and_then([&] { return load(IDS_CAPTURE_ENDED, texts.ended); })
          .and_then([&] { return load(IDS_CAPTURE_INCOMPLETE, texts.incomplete); })
          .and_then([&] { return load(IDS_CAPTURE_WRITING, texts.writing); })
          .and_then([&] { return load(IDS_CAPTURE_WRITTEN, texts.written); })
          .and_then([&] { return load(IDS_CAPTURE_EXPORT_FAILED, texts.export_failed); })
          .and_then([&] { return load(IDS_CAPTURE_NOT_WRITTEN, texts.not_written); })
          .and_then([&] { return load(IDS_CAPTURE_CANCEL_HINT, texts.cancel_hint); })
          .and_then([&] { return load(IDS_CAPTURE_CANCELED, texts.canceled); })
          .and_then([&] { return load(IDS_CAPTURE_FAILED, texts.failed); })
          .and_then([&] { return load(IDS_CAPTURE_STOP_FAILED, texts.stop_failed); })
          .and_then([&] { return load(IDS_CAPTURE_ADMINISTRATOR, texts.administrator); })
          .and_then([&] { return load(IDS_CAPTURE_FOLDER, texts.folder); });
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  return texts;
}

bool LostAny(const services::CaptureLosses& losses) noexcept {
  return losses != services::CaptureLosses{};
}

std::wstring CaptureStarted(std::uint32_t seconds, const CaptureTexts& texts) {
  return seconds == 0 ? texts.recording : FormatText(texts.recording_for, seconds);
}

std::wstring CaptureProgress(const services::CaptureUpdate& capture, const CaptureTexts& texts) {
  const services::CaptureLosses& losses = capture.losses;
  return FormatText(texts.progress, Seconds(capture), capture.events,
                    losses.dropped + losses.unreadable + losses.events_lost);
}

std::wstring CaptureCounts(const services::CaptureUpdate& capture, const CaptureTexts& texts) {
  return FormatText(texts.counts, Seconds(capture), capture.events);
}

std::wstring CaptureDiscarded(const services::CaptureUpdate& capture, const CaptureTexts& texts) {
  return FormatText(texts.discarded, capture.discarded);
}

std::wstring CaptureWritten(std::uint64_t rows, std::wstring_view path, const CaptureTexts& texts) {
  return FormatText(texts.written, rows, path);
}

std::wstring CaptureLossLine(const services::CaptureLosses& losses, const CaptureTexts& texts) {
  return FormatText(texts.losses, losses.dropped, losses.unreadable, losses.events_lost,
                    losses.buffers_lost);
}

std::wstring CaptureStartFailure(const controllers::CaptureFailure& failure, std::wstring_view path,
                                 const CaptureTexts& texts) {
  switch (failure.code) {
    case services::kErrorElevationRequired:
      return texts.administrator;
    case services::kErrorDirectoryNotSupported:
      return CaptureLine(texts.folder, path);
    default:
      return CaptureLine(texts.failed, failure.text);
  }
}

std::wstring CaptureLine(const std::wstring& pattern, std::wstring_view first,
                         std::wstring_view second) {
  return FormatText(pattern, first, second);
}

}  // namespace qi::cli
