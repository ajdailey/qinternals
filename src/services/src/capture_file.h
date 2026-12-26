#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/capture/capture.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event_store.h"
#include "qi/capture/losses.h"
#include "qi/capture/qic_writer.h"
#include "qi/common/expected.h"
#include "qi/native/replacing_file.h"
#include "qi/services/capture_service.h"

namespace qi::services::detail {

using PathText = std::function<std::wstring(std::wstring_view nt_path)>;

// The rows of a capture and what a file of them tells beside.
struct SavedCapture {
  capture::StoreView rows{};
  capture::CaptureFacts facts{};
  PathText path_text{};
  capture::PathNameSource names{};
  bool loaded = false;  // `facts` are a file's; otherwise SaveCapture adds this PC's.
};

// The facts of a recording but for those of the PC. `options` are the start's.
[[nodiscard]] capture::CaptureFacts FactsOf(const capture::CaptureView& view,
                                            const capture::CaptureOptions& options,
                                            std::chrono::milliseconds elapsed);

// The losses of `counts` as CaptureUpdate has them.
[[nodiscard]] CaptureLosses LossesOf(const capture::LossCounts& counts) noexcept;

// The state of a loaded capture.
[[nodiscard]] CaptureUpdate UpdateOf(const capture::LoadedCapture& loaded);

// The path text and the names of the PC that captured, from its file.
[[nodiscard]] PathText PathTextOf(const capture::PathNames& names);

// The file a start or a load is given, made before the capture for the export that follows it: the
// recording cannot be lost to what happens to the folder or the name meanwhile.
struct ReservedFile {
  std::wstring path;
  native::ReplacingFile file;  // Deletes what it made unless an export commits it.
};

// Checks that a file can be put at `path` now and makes the one that will be, with `options`.
// Nullopt for an empty path. On a worker.
[[nodiscard]] Result<std::optional<ReservedFile>> ReserveFile(
    const std::wstring& path, const native::ReplacingOptions& options);

// Writes the file CaptureService::Export describes, through `reserved`, if any, which is for
// `path`, or else through a new one with `options`. When `reserved` itself fails, but for a stop, a
// full disk, a used-up quota or too little free space, a new file is written once from the start,
// and `progress` begins again: the handles of a file made at the start of a recording can be dead
// by its end (a server or a drive that went away and came back). Both fail: ERROR_WRITE_FAULT,
// which names both errors. On a worker.
[[nodiscard]] Result<ExportedFile> SaveCapture(
    const SavedCapture& saved, const std::wstring& path,
    std::optional<native::ReplacingFile> reserved, const native::ReplacingOptions& options,
    const std::stop_token& stop,
    const std::function<void(std::uint64_t written, std::uint64_t total)>& progress);

}  // namespace qi::services::detail
