#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/controllers/capture_controller.h"
#include "qi/services/capture_service.h"

namespace qi::cli {

// The words of qi capture's messages, from qi.exe's string table (cli_resource_ids.h).
struct CaptureTexts {
  std::wstring recording;
  std::wstring recording_for;       // {}: seconds.
  std::wstring costly_unavailable;  // {}: the reason.
  std::wstring progress;            // {0} seconds, {1} events, {2} lost.
  std::wstring counts;              // {0} seconds, {1} events.
  std::wstring discarded;           // {}: events.
  std::wstring losses;         // {0} dropped, {1} unreadable, {2} events_lost, {3} buffers_lost.
  std::wstring ended;          // {}: the reason.
  std::wstring incomplete;     // {}: the reason.
  std::wstring writing;        // {}: the path.
  std::wstring written;        // {0} rows, {1} the path.
  std::wstring export_failed;  // {0} the path, {1} the error.
  std::wstring not_written;    // {}: the path.
  std::wstring cancel_hint;
  std::wstring canceled;
  std::wstring failed;       // {}: the error.
  std::wstring stop_failed;  // {}: the error.
  std::wstring administrator;
  std::wstring folder;  // {}: the path.
};

// Every string of CaptureTexts from the running executable; fails with the first that cannot be
// read.
[[nodiscard]] Result<CaptureTexts> LoadCaptureTexts();

// Whether the capture lost any event.
[[nodiscard]] bool LostAny(const services::CaptureLosses& losses) noexcept;

[[nodiscard]] std::wstring CaptureStarted(std::uint32_t seconds, const CaptureTexts& texts);
[[nodiscard]] std::wstring CaptureProgress(const services::CaptureUpdate& capture,
                                           const CaptureTexts& texts);
[[nodiscard]] std::wstring CaptureCounts(const services::CaptureUpdate& capture,
                                         const CaptureTexts& texts);
[[nodiscard]] std::wstring CaptureDiscarded(const services::CaptureUpdate& capture,
                                            const CaptureTexts& texts);
[[nodiscard]] std::wstring CaptureWritten(std::uint64_t rows, std::wstring_view path,
                                          const CaptureTexts& texts);
[[nodiscard]] std::wstring CaptureLossLine(const services::CaptureLosses& losses,
                                           const CaptureTexts& texts);
// Why a start failed; `path` is the -o file.
[[nodiscard]] std::wstring CaptureStartFailure(const controllers::CaptureFailure& failure,
                                               std::wstring_view path, const CaptureTexts& texts);
// `pattern`, one of CaptureTexts, with its one or two fields.
[[nodiscard]] std::wstring CaptureLine(const std::wstring& pattern, std::wstring_view first,
                                       std::wstring_view second = {});

}  // namespace qi::cli
