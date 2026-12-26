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

#include "capture_file.h"
#include "capture_parts.h"
#include "coalesced_watch.h"
#include "delivering_task.h"
#include "delivery.h"
#include "qi/capture/capture.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event_store.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/qic_reader.h"
#include "qi/capture/qic_writer.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/devices.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/native/replacing_file.h"
#include "qi/paths/path_map.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr milliseconds kProgressPeriod{100};
constexpr std::wstring_view kComponent = L"capture";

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

// A loaded capture file.
struct LoadedFile {
  capture::LoadedCapture capture{};
  detail::PathText path_text{};
};

// The capture and what its tasks share: each holds it, so it outlives the service for them.
class CaptureCore {
 public:
  CaptureCore(const CaptureContext& context, detail::CaptureParts parts)
      : workers_(context.workers),
        dispatcher_(context.dispatcher),
        log_(context.log),
        limits_(parts.limits),
        path_text_(std::move(parts.path_text)),
        names_(std::move(parts.names)),
        capture_(*context.workers, *context.log, std::move(parts.backend),
                 std::move(parts.environment)),
        updates_(*context.dispatcher, L"capture update"),
        recording_{.options = parts.options, .since = {}, .until = {}} {}

  [[nodiscard]] workers::Workers& workers() const noexcept { return *workers_; }
  [[nodiscard]] workers::Dispatcher& dispatcher() const noexcept { return *dispatcher_; }
  [[nodiscard]] LogSink* log() const noexcept { return log_; }

  // On a worker.
  [[nodiscard]] Result<CaptureUpdate> Start(const CaptureStart& start,
                                            const std::stop_token& stop) {
    file_refused_ = false;
    // The rights first: without them a file error would hide what is missing.
    if (const Result<void> elevated = capture_.CheckElevated(); !elevated) {
      return std::unexpected(elevated.error());
    }
    // Deleted again when the start fails.
    Result<std::optional<detail::ReservedFile>> file = detail::ReserveFile(start.file, log_);
    if (!file) {
      file_refused_ = true;
      return std::unexpected(file.error());
    }
    const std::uint64_t shown = capture_.view()->generation;
    Recording last;
    {
      const std::scoped_lock lock(mutex_);
      last = recording_;
      recording_.since.reset();
      recording_.until.reset();
      recording_.options.stacks = start.stacks;
      recording_.options.filter_operations = start.costly;
    }
    const capture::CaptureOptions options = Options();
    if (const Result<void> started = capture_.Start(options, limits_, stop); !started) {
      // Refused before it had a store of its own: the rows are still the last recording's.
      if (capture_.view()->generation == shown) {
        const std::scoped_lock lock(mutex_);
        recording_ = last;
      }
      return std::unexpected(started.error());
    }
    std::shared_ptr<const LoadedFile> replaced;  // Freed here, outside the lock.
    {
      const std::scoped_lock lock(mutex_);
      recording_.since = steady_clock::now();
      loaded_.swap(replaced);
    }
    Keep(*std::move(file));
    return Update();
  }

  // On a worker.
  [[nodiscard]] Result<CaptureUpdate> Stop() {
    {
      const std::scoped_lock lock(mutex_);
      recording_.until = steady_clock::now();
    }
    try {
      static_cast<void>(capture_.Stop());  // The update has the result.
    } catch (...) {
      const std::scoped_lock lock(mutex_);
      recording_.until.reset();  // It still records.
      throw;
    }
    return Update();
  }

  // On a worker.
  [[nodiscard]] Result<CaptureUpdate> Load(const CaptureLoad& load, const std::stop_token& stop) {
    file_refused_ = false;
    Result<std::optional<detail::ReservedFile>> file = detail::ReserveFile(load.output, log_);
    if (!file) {
      file_refused_ = true;
      return std::unexpected(file.error());
    }
    Result<capture::LoadedCapture> read = capture::QicReader().Load(load.file, stop);
    if (!read) {
      if (log_ != nullptr && read.error().code() != kErrorCancelled) {
        log_->Write(LogLevel::kWarn, kComponent, L"load failed: " + read.error().ToString());
      }
      return std::unexpected(read.error());
    }
    detail::PathText path_text = detail::PathTextOf(read->names);
    std::shared_ptr<const LoadedFile> held = std::make_shared<const LoadedFile>(
        LoadedFile{.capture = *std::move(read), .path_text = std::move(path_text)});
    {
      const std::scoped_lock lock(mutex_);
      loaded_.swap(held);  // The one before is freed here, outside the lock.
    }
    capture_.Clear();
    Keep(*std::move(file));
    return Update();
  }

  // Keeps the file of a start or a load for Take, and deletes the one kept before. On a worker.
  void Keep(std::optional<detail::ReservedFile> file) {
    const std::scoped_lock lock(mutex_);
    reserved_.swap(file);  // `file`, a parameter, is deleted after the unlock.
  }
  // The file kept for `path`, once. Any thread.
  [[nodiscard]] std::optional<native::ReplacingFile> Take(const std::wstring& path) {
    const std::scoped_lock lock(mutex_);
    if (!reserved_ || reserved_->path != path) {
      return std::nullopt;
    }
    native::ReplacingFile file = std::move(reserved_->file);
    reserved_.reset();
    return file;
  }

  // As CaptureService::Clear. Controller thread.
  void Clear() {
    std::shared_ptr<const LoadedFile> replaced;
    {
      const std::scoped_lock lock(mutex_);
      if (loaded_) {
        replaced = std::make_shared<const LoadedFile>(
            LoadedFile{.capture = {.facts = loaded_->capture.facts, .names = {}},
                       .path_text = loaded_->path_text});
        loaded_.swap(replaced);
      }
    }
    if (replaced) {
      static_cast<void>(workers_->Submit(
          workers::Pool::kIo, L"loaded capture release",
          [held = std::move(replaced)](const std::stop_token& /*stop*/) mutable { held.reset(); }));
    }
    capture_.Clear();
  }

  // The state now. Any thread.
  [[nodiscard]] CaptureUpdate Update() const {
    const std::shared_ptr<const capture::CaptureView> view = capture_.view();
    if (std::optional<CaptureUpdate> loaded = LoadedUpdate(*view)) {
      return *std::move(loaded);
    }
    CaptureUpdate update{.status = StatusOf(view->phase),
                         .events = view->events,
                         .discarded = view->discarded,
                         .clearing = view->clearing,
                         .losses = detail::LossesOf(view->losses),
                         .elapsed = Elapsed(),
                         .lag = view->lag,
                         .costly = view->filter.on                    ? CostlyRows::kOn
                                   : view->filter.unavailable.empty() ? CostlyRows::kOff
                                                                      : CostlyRows::kUnavailable,
                         .costly_reason = view->filter.unavailable,
                         .reason = view->reason,
                         .ended = view->ended,
                         .complete = view->complete,
                         .file_refused = file_refused_};
    update.losses.dropped = std::max(view->dropped, update.losses.dropped);
    return update;
  }

  // The rows now and what a file of them tells. Controller thread.
  [[nodiscard]] detail::SavedCapture RowsNow() const {
    const std::shared_ptr<const capture::CaptureView> view = capture_.view();
    {
      const std::scoped_lock lock(mutex_);
      if (Shows(*view)) {
        const capture::LoadedCapture& loaded = loaded_->capture;
        return {.rows = loaded.rows,
                .facts = loaded.facts,
                .path_text = loaded_->path_text,
                .names = [names = loaded.names](std::wstring_view /*missed*/) { return names; },
                .loaded = true};
      }
    }
    return {.rows = view->store ? view->store->View() : capture::StoreView(),
            .facts = detail::FactsOf(*view, Options(), Elapsed()),
            .path_text = path_text_,
            .names = names_};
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
  // The last start's.
  struct Recording {
    capture::CaptureOptions options;
    std::optional<steady_clock::time_point> since;  // The capture runs from here
    std::optional<steady_clock::time_point> until;  // to here.
  };

  // Whether the loaded capture is the one shown: a recording is from its start on. Under mutex_.
  [[nodiscard]] bool Shows(const capture::CaptureView& view) const {
    return loaded_ != nullptr && view.phase == capture::CapturePhase::kStopped;
  }
  // The state of the loaded capture; nullopt while a recording shows.
  [[nodiscard]] std::optional<CaptureUpdate> LoadedUpdate(const capture::CaptureView& view) const {
    const std::scoped_lock lock(mutex_);
    if (!Shows(view)) {
      return std::nullopt;
    }
    CaptureUpdate update = detail::UpdateOf(loaded_->capture);
    update.file_refused = file_refused_;
    return update;
  }
  [[nodiscard]] capture::CaptureOptions Options() const {
    const std::scoped_lock lock(mutex_);
    return recording_.options;
  }
  [[nodiscard]] milliseconds Elapsed() const {
    const std::scoped_lock lock(mutex_);
    const std::optional<steady_clock::time_point>& since = recording_.since;
    return since ? std::chrono::duration_cast<milliseconds>(
                       recording_.until.value_or(steady_clock::now()) - *since)
                 : milliseconds{0};
  }

  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
  LogSink* log_;
  capture::StoreLimits limits_;
  detail::PathText path_text_;
  capture::PathNameSource names_;
  capture::Capture capture_;
  detail::CoalescedWatch<CaptureUpdate> updates_;
  workers::TimerHandle timer_;             // The controller thread's.
  std::atomic<bool> file_refused_{false};  // CaptureUpdate::file_refused.
  mutable std::mutex mutex_;               // Guards the members below; held for no call.
  Recording recording_;
  std::shared_ptr<const LoadedFile> loaded_;  // Null before a load and after a start.
  std::optional<detail::ReservedFile> reserved_;
};

// Writes the rows of an export and posts its progress.
[[nodiscard]] Result<ExportedFile> RunExport(
    CaptureCore& core, const detail::SavedCapture& rows, const std::wstring& path,
    std::uint64_t generation, const std::shared_ptr<Updates<ExportProgress>>& progress,
    const std::stop_token& stop) {
  steady_clock::time_point next = steady_clock::now();
  return detail::SaveCapture(
      rows, path, core.Take(path), core.log(), stop,
      [&](std::uint64_t written, std::uint64_t total) {
        if (steady_clock::now() < next) {
          return;
        }
        next = steady_clock::now() + kProgressPeriod;
        core.dispatcher().Post(L"capture export progress", [progress, generation, written, total] {
          (*progress)(generation, {.written = written, .total = total});
        });
      });
}

class SystemCaptureService final : public CaptureService {
 public:
  SystemCaptureService(const CaptureContext& context, detail::CaptureParts parts)
      : core_(std::make_shared<CaptureCore>(context, std::move(parts))) {
    // A console that closes ends the process without destructors.
    context.workers->AddShutdownStep(workers::Phase::kRelease, L"capture file",
                                     [core = std::weak_ptr(core_)] {
                                       if (const auto held = core.lock()) {
                                         held->Keep(std::nullopt);
                                       }
                                     });
  }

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
    core_->Clear();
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

  Ticket Load(CaptureLoad load, std::uint64_t generation, BusyGuard busy,
              Completion<CaptureUpdate> done) override {
    return detail::TicketOf(core_->workers().Submit(
        workers::Pool::kIo, L"capture load",
        detail::DeliveringTask(
            MakeDelivery(L"capture loaded", generation, std::move(busy), Busy::kBusy,
                         std::move(done)),
            [core = core_, input = std::move(load)](const std::stop_token& stop) {
              return core->Load(input, stop);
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

namespace detail {

std::unique_ptr<CaptureService> MakeCaptureService(const CaptureContext& context,
                                                   CaptureParts parts) {
  return std::make_unique<SystemCaptureService>(context, std::move(parts));
}

}  // namespace detail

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
