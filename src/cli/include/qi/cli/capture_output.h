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
  std::wstring recording_for;       // {}: seconds,
  std::wstring recording_for_one;   // or one.
  std::wstring costly_unavailable;  // {}: the reason.
  std::wstring events;              // {}: how many,
  std::wstring event;               // or one.
  std::wstring progress;            // {0} seconds, {1} `events`, {2} lost.
  std::wstring counts;              // {0} seconds, {1} `events`.
  std::wstring discarded;           // {}: events,
  std::wstring discarded_one;       // or one.
  std::wstring losses;              // {}: those of the next four that apply.
  std::wstring dropped;             // {}: CaptureLosses::dropped,
  std::wstring unreadable;          // unreadable,
  std::wstring events_lost;         // events_lost,
  std::wstring buffers_lost;   // or, when Windows lost buffers and counted no event in them, this.
  std::wstring ended;          // {}: the reason.
  std::wstring incomplete;     // {}: the reason.
  std::wstring writing;        // {}: the path.
  std::wstring written;        // {0} rows, {1} the path.
  std::wstring written_one;    // One row. {}: the path.
  std::wstring kept;           // {0} the path, {1} the path written instead.
  std::wstring held;           // {0} the path, {1} the finished file's temporary path.
  std::wstring export_failed;  // {0} the path, {1} the error.
  std::wstring not_written;    // {}: the path.
  std::wstring cancel_hint;
  std::wstring canceled;
  std::wstring failed;       // {}: the error.
  std::wstring stop_failed;  // {}: the error.
  std::wstring administrator;
  std::wstring folder;        // {}: the path.
  std::wstring file_refused;  // {0} the path, {1} one of the next five.
  std::wstring no_folder;     // {}: the Windows error code, as in the four below.
  std::wstring read_only;
  std::wstring in_use;
  std::wstring access_denied;
  std::wstring disk_full;
  std::wstring reading;        // {}: the --load path.
  std::wstring load_failed;    // {0} the path, {1} the error or one of the last eight.
  std::wstring load_canceled;  // {}: the path.
  std::wstring not_capture;    // {}: the Windows error code, as in the seven below.
  std::wstring other_version;  // Its format is another than this one reads.
  std::wstring damaged;
  std::wstring too_large;
  std::wstring no_memory;
  std::wstring no_file;
  std::wstring load_in_use;
  std::wstring load_denied;
  std::wstring load_elevated;
  // {}: the error. The sizes are in one for want of free space, and not in Windows' own for a
  // volume that takes no file this large.
  std::wstring no_space;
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
// The reasons that lost an event.
[[nodiscard]] std::wstring CaptureLossLine(const services::CaptureLosses& losses,
                                           const CaptureTexts& texts);
// Why a start failed; `path` is the -o file, and `file_refused` CaptureUpdate::file_refused.
[[nodiscard]] std::wstring CaptureStartFailure(const controllers::CaptureFailure& failure,
                                               bool file_refused, std::wstring_view path,
                                               const CaptureTexts& texts);
// Why the file was not written. What the user can put right is told, there and for a file a start
// refused, as what is wrong with `path` and what to do; the rest is Error::ToString.
[[nodiscard]] std::wstring CaptureExportFailure(const controllers::CaptureFailure& failure,
                                                std::wstring_view path, const CaptureTexts& texts);
// Why the --load file at `path` was not read, as CaptureExportFailure.
[[nodiscard]] std::wstring CaptureLoadFailure(const controllers::CaptureFailure& failure,
                                              std::wstring_view path, const CaptureTexts& texts);
// `pattern`, one of CaptureTexts, with its one or two fields.
[[nodiscard]] std::wstring CaptureLine(const std::wstring& pattern, std::wstring_view first,
                                       std::wstring_view second = {});

}  // namespace qi::cli
