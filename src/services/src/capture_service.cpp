#include "qi/services/capture_service.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "capture_parts.h"
#include "coalesced_watch.h"
#include "delivering_task.h"
#include "delivery.h"
#include "qi/capture/capture.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event_store.h"
#include "qi/capture/losses.h"
#include "qi/capture/open_objects.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/native/replacing_file.h"
#include "qi/native/system_info.h"
#include "qi/paths/path_map.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr milliseconds kProgressPeriod{100};

[[nodiscard]] CaptureStatus StatusOf(capture::CapturePhase phase) noexcept {
  switch (phase) {
    case capture::CapturePhase::kStarting:
      return CaptureStatus::kStarting;
    case capture::CapturePhase::kRunning:
      return CaptureStatus::kRunning;
    case capture::CapturePhase::kEnded:
    case capture::CapturePhase::kFailed:
      return CaptureStatus::kEnded;
    case capture::CapturePhase::kStopping:
      return CaptureStatus::kStopping;
    case capture::CapturePhase::kStopped:
      break;
  }
  return CaptureStatus::kStopped;
}

// The capture and what its tasks share: each holds it, so it outlives the service for them.
class CaptureCore {
 public:
  CaptureCore(const CaptureContext& context, detail::CaptureParts parts)
      : workers_(context.workers),
        dispatcher_(context.dispatcher),
        log_(context.log),
        options_(parts.options),
        limits_(parts.limits),
        path_text_(std::move(parts.path_text)),
        capture_(*context.workers, *context.log, std::move(parts.backend),
                 std::move(parts.environment)),
        updates_(*context.dispatcher, L"capture update") {}

  [[nodiscard]] workers::Workers& workers() const noexcept { return *workers_; }
  [[nodiscard]] workers::Dispatcher& dispatcher() const noexcept { return *dispatcher_; }
  [[nodiscard]] LogSink* log() const noexcept { return log_; }
  [[nodiscard]] capture::Capture& capture() noexcept { return capture_; }

  // On a worker.
  [[nodiscard]] Result<CaptureUpdate> Start(const CaptureStart& start,
                                            const std::stop_token& stop) {
    file_refused_ = false;
    // The rights first: without them a file error would hide what is missing.
    if (const Result<void> elevated = capture_.CheckElevated(); !elevated) {
      return std::unexpected(elevated.error());
    }
    if (const Result<void> writable = CheckFile(start.file); !writable) {
      file_refused_ = true;
      return std::unexpected(writable.error());
    }
    {
      const std::scoped_lock lock(mutex_);
      since_.reset();
      until_.reset();
      stacks_ = start.stacks;
    }
    capture::CaptureOptions options = options_;
    options.stacks = start.stacks;
    options.filter_operations = start.costly;
    if (const Result<void> started = capture_.Start(options, limits_, stop); !started) {
      return std::unexpected(started.error());
    }
    {
      const std::scoped_lock lock(mutex_);
      since_ = steady_clock::now();
    }
    return Update();
  }

  // On a worker.
  [[nodiscard]] Result<CaptureUpdate> Stop() {
    {
      const std::scoped_lock lock(mutex_);
      until_ = steady_clock::now();
    }
    try {
      static_cast<void>(capture_.Stop());  // The update has the result.
    } catch (...) {
      const std::scoped_lock lock(mutex_);
      until_.reset();  // It still records.
      throw;
    }
    return Update();
  }

  // The state now. Any thread.
  [[nodiscard]] CaptureUpdate Update() const {
    const std::shared_ptr<const capture::CaptureView> view = capture_.view();
    CaptureUpdate update{
        .status = StatusOf(view->phase),
        .events = view->events,
        .discarded = view->discarded,
        .clearing = view->clearing,
        .losses = {.dropped = std::max(view->dropped, view->losses.dropped),
                   .unreadable = view->losses.decode_failed + view->losses.oversized +
                                 view->losses.decoder_threw,
                   .events_lost = view->losses.events_lost,
                   .buffers_lost = view->losses.buffers_lost},
        .lag = view->lag,
        .costly = view->filter.on                    ? CostlyRows::kOn
                  : view->filter.unavailable.empty() ? CostlyRows::kOff
                                                     : CostlyRows::kUnavailable,
        .costly_reason = view->filter.unavailable,
        .reason = view->reason,
        .complete = view->complete,
        .file_refused = file_refused_};
    const std::scoped_lock lock(mutex_);
    if (since_) {
      update.elapsed =
          std::chrono::duration_cast<milliseconds>(until_.value_or(steady_clock::now()) - *since_);
    }
    return update;
  }

  // The rows now and their format. Controller thread.
  struct Rows {
    capture::StoreView view;
    capture::CsvFormat format;
  };
  [[nodiscard]] Rows RowsNow() const {
    const std::shared_ptr<const capture::CaptureView> view = capture_.view();
    return {.view = view->store ? view->store->View() : capture::StoreView(),
            .format = {.clock = view->clock, .stacks = stacks(), .path_text = path_text_}};
  }

  // Offers the state every capture::kViewPeriod, until EndUpdates. Controller thread, as is
  // EndUpdates.
  void BeginUpdates(const std::shared_ptr<CaptureCore>& self, std::uint64_t generation,
                    Updates<CaptureUpdate> updates) {
    EndUpdates();
    updates_.Watch(generation, std::move(updates));
    timer_ = workers_->Every(capture::kViewPeriod, workers::Pool::kCpu, L"capture updates",
                             [self, epoch = updates_.Epoch()](const std::stop_token& /*stop*/) {
                               self->updates_.OfferFrom(epoch, self->Update());
                             });
  }
  void EndUpdates() {
    if (timer_.valid()) {
      std::exchange(timer_, workers::TimerHandle()).Cancel();
    }
    updates_.Stop();
  }

 private:
  // Whether a file can be put at `path` now; an empty one is not looked at.
  [[nodiscard]] Result<void> CheckFile(const std::wstring& path) const {
    if (path.empty()) {
      return {};
    }
    const Result<native::PathKind> kind = native::QueryPathKind(path);
    if (kind && *kind == native::PathKind::kDirectory) {
      return std::unexpected(Error::Win32(kErrorDirectoryNotSupported, path));
    }
    if (Result<void> replaceable = native::CheckReplaceable(path); !replaceable) {
      return replaceable;
    }
    const Result<native::ReplacingFile> tried = native::ReplacingFile::Create(path, log_);
    return tried ? Result<void>() : std::unexpected(tried.error());
  }

  [[nodiscard]] bool stacks() const {
    const std::scoped_lock lock(mutex_);
    return stacks_;
  }

  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
  LogSink* log_;
  capture::CaptureOptions options_;
  capture::StoreLimits limits_;
  std::function<std::wstring(std::wstring_view)> path_text_;
  capture::Capture capture_;
  detail::CoalescedWatch<CaptureUpdate> updates_;
  workers::TimerHandle timer_;                     // The controller thread's.
  std::atomic<bool> file_refused_{false};          // CaptureUpdate::file_refused.
  mutable std::mutex mutex_;                       // Guards the members below; held for no call.
  bool stacks_ = true;                             // The last start's.
  std::optional<steady_clock::time_point> since_;  // The capture runs from here
  std::optional<steady_clock::time_point> until_;  // to here.
};

// Writes the rows of an export and posts its progress.
[[nodiscard]] Result<ExportedFile> RunExport(
    const CaptureCore& core, const CaptureCore::Rows& rows, const std::wstring& path,
    std::uint64_t generation, const std::shared_ptr<Updates<ExportProgress>>& progress,
    const std::stop_token& stop) {
  capture::CsvFormat format = rows.format;
  format.offset_minutes = native::LocalTimeAt(format.clock.system_time).offset_minutes;
  steady_clock::time_point next = steady_clock::now();
  Result<capture::CsvFile> file =
      capture::CsvExporter(std::move(format), core.log())
          .Write(rows.view, path, stop, [&](std::uint64_t written, std::uint64_t total) {
            if (steady_clock::now() < next) {
              return;
            }
            next = steady_clock::now() + kProgressPeriod;
            core.dispatcher().Post(L"capture export progress",
                                   [progress, generation, written, total] {
                                     (*progress)(generation, {.written = written, .total = total});
                                   });
          });
  if (!file) {
    return std::unexpected(file.error());
  }
  return ExportedFile{.rows = file->rows, .path = std::move(file->path), .held = file->held};
}

class SystemCaptureService final : public CaptureService {
 public:
  SystemCaptureService(const CaptureContext& context, detail::CaptureParts parts)
      : core_(std::make_shared<CaptureCore>(context, std::move(parts))) {}

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Start(CaptureStart start, std::uint64_t generation, BusyGuard busy,
               Updates<CaptureUpdate> updates, Completion<CaptureUpdate> done) override {
    core_->BeginUpdates(core_, generation, std::move(updates));
    Completion<CaptureUpdate> ending = [core = core_, wrapped = std::move(done)](
                                           std::uint64_t started,
                                           Result<CaptureUpdate> result) mutable {
      if (!result) {
        core->EndUpdates();
      }
      wrapped(started, std::move(result));
    };
    return detail::TicketOf(core_->workers().Submit(
        workers::Pool::kIo, L"capture start",
        detail::DeliveringTask(
            MakeDelivery(L"capture started", generation, std::move(busy), Busy::kBusy,
                         std::move(ending)),
            [core = core_, input = std::move(start)](const std::stop_token& stop) {
              return core->Start(input, stop);
            })));
  }

  void Stop(std::uint64_t generation, BusyGuard busy, Completion<CaptureUpdate> done) override {
    Completion<CaptureUpdate> ending = [core = core_, wrapped = std::move(done)](
                                           std::uint64_t stopped,
                                           Result<CaptureUpdate> result) mutable {
      // A stop that failed can leave the capture running.
      if (result || core->Update().status != CaptureStatus::kRunning) {
        core->EndUpdates();
      }
      wrapped(stopped, std::move(result));
    };
    auto work = [core = core_](const std::stop_token& /*stop*/) { return core->Stop(); };
    if (busy.raises_busy()) {
      static_cast<void>(core_->workers().Submit(
          workers::Pool::kIo, L"capture stop",
          detail::DeliveringTask(MakeDelivery(L"capture stopped", generation, std::move(busy),
                                              Busy::kBusy, std::move(ending)),
                                 std::move(work))));
      return;
    }
    static_cast<void>(core_->workers().Submit(
        workers::Pool::kIo, L"capture end",
        detail::DeliveringTask(MakeDelivery(L"capture ended", generation, std::move(busy),
                                            Busy::kContinuous, std::move(ending)),
                               std::move(work))));
  }

  [[nodiscard]] CaptureUpdate Current() const override { return core_->Update(); }

  CaptureUpdate Clear() override {
    core_->capture().Clear();
    return core_->Update();
  }

  Ticket Export(std::wstring path, std::uint64_t generation, BusyGuard busy,
                Updates<ExportProgress> progress, Completion<ExportedFile> done) override {
    return detail::TicketOf(core_->workers().Submit(
        workers::Pool::kIo, L"capture export",
        detail::DeliveringTask(
            MakeDelivery(L"capture exported", generation, std::move(busy), Busy::kBusy,
                         std::move(done)),
            [core = core_, rows = core_->RowsNow(), target = std::move(path), generation,
             shared = std::make_shared<Updates<ExportProgress>>(std::move(progress))](
                const std::stop_token& stop) {
              return RunExport(*core, rows, target, generation, shared, stop);
            })));
  }

 private:
  template <typename T>
  [[nodiscard]] std::unique_ptr<detail::Delivery<T>> MakeDelivery(workers::TaskName name,
                                                                  std::uint64_t generation,
                                                                  BusyGuard busy, Busy stated,
                                                                  Completion<T> done) const {
    return std::make_unique<detail::Delivery<T>>(core_->dispatcher(), name, generation,
                                                 std::move(busy), stated, std::move(done));
  }

  std::shared_ptr<CaptureCore> core_;
};

// An eighth of the physical memory; the least a store takes when it cannot be read.
[[nodiscard]] capture::StoreLimits SystemStoreLimits() {
  const Result<native::PerformanceCounters> memory = native::QueryPerformanceCounters();
  return capture::DefaultStoreLimits(memory ? memory->physical_total : 0);
}

}  // namespace

namespace detail {

std::unique_ptr<CaptureService> MakeCaptureService(const CaptureContext& context,
                                                   CaptureParts parts) {
  return std::make_unique<SystemCaptureService>(context, std::move(parts));
}

}  // namespace detail

std::unique_ptr<CaptureService> MakeCaptureService(const CaptureContext& context) {
  workers::TerminableWorker& names = context.workers->Terminable(L"capture-names");
  const auto paths =
      std::make_shared<const paths::PathMap>(std::make_unique<paths::SystemDeviceSource>());
  return detail::MakeCaptureService(
      context,
      {.backend = capture::MakeSystemCaptureBackend(
           capture::MakeSystemOpenObjects(names, *context.report, *context.log)),
       .environment = capture::SystemCaptureEnvironment(),
       .limits = SystemStoreLimits(),
       .path_text = [paths](std::wstring_view nt_path) { return paths->ToDisplay(nt_path); }});
}

}  // namespace qi::services
