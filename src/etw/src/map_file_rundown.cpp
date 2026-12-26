#include "qi/etw/map_file_rundown.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/rundown_session.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::wstring_view kComponent = L"etw";
constexpr std::wstring_view kRundownKind = L"rundown";
constexpr std::uint32_t kErrorAccessDenied = 5;  // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorCancelled = 1223;  // ERROR_CANCELLED
constexpr std::uint32_t kRundownBufferKib = 256;
constexpr std::uint32_t kRundownMinimumBuffers = 64;
constexpr std::uint32_t kRundownMaximumBuffers = 256;
constexpr std::chrono::seconds kDrainBound{10};

}  // namespace

SessionSpec MapFileRundownSession() {
  return {.kind = std::wstring(kRundownKind),
          .mode = native::EtwLoggerMode::kSystemLogger,
          .providers = {},
          .classic_flags = classic_flag::kImageLoad | classic_flag::kVaMap |
                           classic_flag::kFileIoInit | classic_flag::kFileIo |
                           classic_flag::kDiskFileIo | classic_flag::kDiskIo,
          .buffer_kib = kRundownBufferKib,
          .minimum_buffers = kRundownMinimumBuffers,
          .maximum_buffers = kRundownMaximumBuffers,
          .flush_timer = std::chrono::seconds{1},
          .stacks = false};
}

bool RundownCounts::Complete() const {
  return losses && losses->events_lost == 0 && losses->real_time_buffers_lost == 0 &&
         lost_notices == 0 && decode_failures == 0 &&
         FileIoEvents(file_io::kMapFileRundownStart) != 0 && image_starts != 0;
}

std::wstring ToText(const RundownCounts& counts) {
  std::wstring text = std::format(
      L"{} map events, {} image start events, name events {} (0), {} (32), {} (36), views named {} "
      L"by name events and {} by image events, {} views without an end event, file keys: {} with "
      L"two "
      L"image names, {} with another image name than their name event's, {} of {} without a name, "
      L"{} events not decoded, {} loss events, ",
      counts.FileIoEvents(file_io::kMapFileRundownStart), counts.image_starts,
      counts.FileIoEvents(file_io::kName), counts.FileIoEvents(file_io::kFileCreate),
      counts.FileIoEvents(file_io::kFileRundown), counts.views_named_by_event,
      counts.views_named_by_image, counts.views_without_end, counts.keys_with_two_images,
      counts.keys_image_not_event, counts.keys_without_name, counts.view_keys,
      counts.decode_failures, counts.lost_notices);
  text += counts.losses ? std::format(L"{} events and {} buffers lost", counts.losses->events_lost,
                                      counts.losses->real_time_buffers_lost)
                        : std::wstring(L"events and buffers lost unknown");
  text += std::format(L", start to stop {} ms, stop to drained {} ms", counts.start_to_stop.count(),
                      counts.stop_to_drained.count());
  if (counts.first_failure) {
    text += L"; first not decoded: " + counts.first_failure->ToString();
  }
  return text;
}

MapFileRundown::Run MakeMapFileRundownRun(workers::Workers& workers, LogSink& log,
                                          std::unique_ptr<SessionBackend> backend,
                                          std::optional<std::uint32_t> pid) {
  const std::shared_ptr<SessionBackend> shared = std::move(backend);
  const auto session =
      std::make_shared<RundownSession>(workers, log, shared,
                                       RundownSession::Options{.what = L"map-file rundown",
                                                               .spec = MapFileRundownSession(),
                                                               .attach_bound = kDrainBound,
                                                               .drain_bound = kDrainBound});
  return [shared, session, &log, pid](const std::stop_token& stop) -> Result<RundownViews> {
    if (!shared->Elevated()) {
      return std::unexpected(
          Error::Win32(kErrorAccessDenied, L"map-file rundown: administrator rights needed"));
    }
    const auto collector = std::make_shared<RundownCollector>();
    const Result<RundownSession::End> end =
        session->Run([collector](const native::EtwEvent& event) { collector->Add(event); }, stop);
    if (!end) {
      return std::unexpected(end.error());
    }
    RundownViews result{.views = collector->Views(pid), .counts = collector->Counts()};
    result.counts.losses = end->losses;
    result.counts.start_to_stop = end->start_to_stop;
    result.counts.stop_to_drained = end->stop_to_drained;
    if (!result.counts.Complete()) {
      log.Write(LogLevel::kWarn, kComponent,
                L"map-file rundown incomplete: " + ToText(result.counts));
    }
    return result;
  };
}

MapFileRundown::MapFileRundown(Run run, Clock now) : run_(std::move(run)), now_(std::move(now)) {
  if (!now_) {
    now_ = [] { return std::chrono::steady_clock::now(); };
  }
}

std::size_t MapFileRundown::waiting() {
  const std::scoped_lock lock(mutex_);
  return waiting_;
}

Result<RundownViews> MapFileRundown::Views(const std::stop_token& stop,
                                           std::chrono::milliseconds reuse) {
  std::unique_lock lock(mutex_);
  if (kept_) {
    const auto age = now_() - kept_->ended;
    if (age >= kMaxRundownReuse) {
      kept_.reset();
    } else if (age < std::min<std::chrono::steady_clock::duration>(reuse, kMaxRundownReuse)) {
      return *kept_->result;
    }
  }
  if (running_) {
    const std::shared_ptr<Pending> shared = running_;
    ++waiting_;
    const bool done = changed_.wait(lock, stop, [&shared] { return shared->result != nullptr; });
    --waiting_;
    if (!done) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"map-file rundown canceled"));
    }
    return *shared->result;
  }
  const auto mine = std::make_shared<Pending>();
  // Made before the run, so a run that ends out of memory still has a result to share.
  Outcome outcome{.result = std::make_shared<const Result<RundownViews>>(
                      std::unexpected(Error::Win32(kErrorOutOfMemory, L"map-file rundown"))),
                  .ended = {}};
  running_ = mine;
  lock.unlock();
  RunInto(outcome, stop);
  // From here to the notify nothing allocates: every waiting caller gets a result.
  lock.lock();
  mine->result = outcome.result;
  running_.reset();
  if (*outcome.result && (*outcome.result)->counts.Complete()) {
    kept_ = outcome;
  }
  lock.unlock();
  changed_.notify_all();
  return *outcome.result;
}

void MapFileRundown::RunInto(Outcome& outcome, const std::stop_token& stop) noexcept {
  try {
    try {
      const auto result = std::make_shared<const Result<RundownViews>>(run_(stop));
      outcome = Outcome{.result = result, .ended = now_()};
    } catch (const std::exception&) {
      outcome.result = std::make_shared<const Result<RundownViews>>(std::unexpected(
          Error::Win32(kErrorOutOfMemory, L"map-file rundown: " + CurrentExceptionText())));
    }
  } catch (...) {
    return;  // Out of memory in the text: the outcome keeps the failure it came with.
  }
}

}  // namespace qi::etw
