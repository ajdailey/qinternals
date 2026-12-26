#include <chrono>
#include <memory>
#include <string_view>
#include <utility>

#include "capture_parts.h"
#include "qi/capture/capture.h"
#include "qi/capture/event_store.h"
#include "qi/capture/open_objects.h"
#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/processes.h"
#include "qi/paths/path_map.h"
#include "qi/services/capture_service.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

// An eighth of the physical memory; the least a store takes when it cannot be read.
[[nodiscard]] capture::StoreLimits SystemStoreLimits() {
  const Result<native::PerformanceCounters> memory = native::QueryPerformanceCounters();
  return capture::DefaultStoreLimits(memory ? memory->physical_total : 0);
}

// The names of `paths`, read again when `missed` is a path none of them covers.
[[nodiscard]] capture::PathNames NamesOf(const paths::PathMap& paths, std::wstring_view missed) {
  if (!missed.empty()) {
    static_cast<void>(paths.ToDisplay(missed));
  }
  paths::DeviceTable devices = paths.Devices();
  capture::PathNames names{.windows_directory = std::move(devices.windows_directory),
                           .user_sid = std::move(devices.user_sid)};
  for (native::DriveDevice& drive : devices.drives) {
    names.drives.push_back({.letter = drive.letter, .device = std::move(drive.target)});
  }
  return names;
}

}  // namespace

std::unique_ptr<CaptureService> MakeCaptureService(const CaptureContext& context) {
  workers::TerminableWorker& names = context.workers->Terminable(L"capture-names");
  // Shorter than elsewhere: the merge holds a start's row for 2 s.
  constexpr std::chrono::milliseconds kCommandLineDeadline{250};
  auto reads = std::make_shared<workers::BoundedProcessReads>(
      context.workers->Terminable(L"capture-reads", kCommandLineDeadline));
  const auto paths =
      std::make_shared<const paths::PathMap>(std::make_unique<paths::SystemDeviceSource>());
  return detail::MakeCaptureService(
      context,
      {.backend = capture::MakeSystemCaptureBackend(
           capture::MakeSystemOpenObjects(names, *context.report, *context.log)),
       .environment = capture::SystemCaptureEnvironment(std::move(reads)),
       .limits = SystemStoreLimits(),
       .path_text = [paths](std::wstring_view nt_path) { return paths->ToDisplay(nt_path); },
       .names = [paths](std::wstring_view missed) { return NamesOf(*paths, missed); }});
}

}  // namespace qi::services
