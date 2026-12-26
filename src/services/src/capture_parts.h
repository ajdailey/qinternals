#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "qi/capture/capture.h"
#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_writer.h"
#include "qi/native/replacing_file.h"
#include "qi/services/capture_service.h"

namespace qi::services::detail {

// What a capture runs over.
struct CaptureParts {
  std::unique_ptr<capture::CaptureBackend> backend;
  capture::CaptureEnvironment environment;
  capture::CaptureOptions options{};  // Those CaptureStart does not name.
  capture::StoreLimits limits{};
  std::function<std::wstring(std::wstring_view nt_path)> path_text{};  // For a CSV file.
  capture::PathNameSource names{};                                     // For a capture file.
  // native::ReplacingOptions::before_step of each file made. Set by tests only.
  std::function<std::uint32_t(native::ReplacingStep step)> before_file_step{};
  // native::ReplacingOptions::space of each. Set by tests only.
  std::function<native::VolumeSpace()> file_space{};
};

[[nodiscard]] std::unique_ptr<CaptureService> MakeCaptureService(const CaptureContext& context,
                                                                 CaptureParts parts);

}  // namespace qi::services::detail
