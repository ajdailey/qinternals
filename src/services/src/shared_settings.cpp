#include "shared_settings.h"

#include <wil/resource.h>

#include <chrono>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/services/shell_services.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

// How often a flush waiting for a save in progress reads its stop token.
constexpr std::chrono::milliseconds kSavePoll{10};

}  // namespace

SharedSettings::SharedSettings(ShellContext context, settings::Settings initial,
                               SaveRetries retries)
    : context_(std::move(context)), retries_(retries), current_(std::move(initial)) {
  if (context_.store != nullptr && context_.store->saving_disabled()) {
    reported_ = true;  // SettingsService::WatchSaves delivers it at once.
  }
}

void SharedSettings::SetSaveListener(std::function<void(const SaveState&)> listener) {
  listener_ = std::move(listener);
}

settings::Settings SharedSettings::current() const {
  const std::scoped_lock lock(mutex_);
  return current_;
}

void SharedSettings::Change(
    const std::function<settings::Settings(const settings::Settings&)>& change) {
  static_cast<void>(ChangeAndQueue(change));
}

void SharedSettings::ChangeOnWorker(
    const std::function<settings::Settings(const settings::Settings&)>& change) {
  if (!ChangeAndQueue(change)) {
    SaveDirty();
  }
}

bool SharedSettings::ChangeAndQueue(
    const std::function<settings::Settings(const settings::Settings&)>& change) {
  {
    const std::scoped_lock lock(mutex_);
    current_ = change(current_);
    dirty_ = true;
    if (saving_ || context_.store == nullptr) {
      return true;
    }
    saving_ = true;
  }
  auto not_queued = wil::scope_exit([this] {
    const std::scoped_lock lock(mutex_);
    saving_ = false;
  });
  const workers::OperationHandle save = context_.workers->Submit(
      workers::Pool::kIo, L"save settings",
      [self = shared_from_this()](const std::stop_token& /*stop*/) { self->SaveDirty(); },
      workers::Priority::kNormal, workers::AtStop::kRun);
  if (save.status() == workers::OperationStatus::kRefused) {
    return false;
  }
  not_queued.release();
  return true;
}

Result<void> SharedSettings::Flush(const std::stop_token& stop) {
  if (context_.store == nullptr) {
    return {};
  }
  std::unique_lock running(run_mutex_, std::defer_lock);
  while (!running.try_lock_for(kSavePoll)) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"flush settings"));
    }
  }
  {
    const std::scoped_lock lock(mutex_);
    if (!dirty_ && !unsaved_) {
      return {};
    }
  }
  Result<void> saved = SaveCurrent();
  if (saved) {
    return saved;
  }
  if (context_.store->saving_disabled()) {
    const std::scoped_lock lock(mutex_);
    unsaved_ = false;  // Reported here; no later write can save it.
  } else {
    Retry();
  }
  return saved;
}

void SharedSettings::SaveDirty() {
  auto threw = wil::scope_exit([this] {
    const std::scoped_lock lock(mutex_);
    saving_ = false;
  });
  for (;;) {
    const std::scoped_lock running(run_mutex_);
    {
      const std::scoped_lock lock(mutex_);
      if (!dirty_) {
        saving_ = false;
        threw.release();
        return;
      }
    }
    if (const Result<void> saved = SaveCurrent(); !saved) {
      Retry();
    }
  }
}

Result<void> SharedSettings::SaveCurrent() {
  {
    const std::scoped_lock lock(mutex_);
    dirty_ = false;
    unsaved_ = true;
  }
  Result<void> saved = context_.store->Save(current());
  if (saved) {
    const std::scoped_lock lock(mutex_);
    unsaved_ = false;
  }
  Report(saved);
  return saved;
}

void SharedSettings::Report(const Result<void>& saved) {
  std::optional<bool> now;
  if (!saved) {
    now = context_.store->saving_disabled();
  }
  if (std::exchange(reported_, now) == now || !listener_) {
    return;
  }
  listener_({.error = saved ? std::nullopt : std::optional(saved.error()),
             .for_the_run = now.value_or(false)});
}

void SharedSettings::Retry() {
  if (context_.store->saving_disabled()) {
    return;
  }
  tries_left_ = retries_.tries;
  if (retry_timer_) {
    return;
  }
  const workers::TimerHandle timer =
      context_.workers->Every(retries_.period, workers::Pool::kIo, L"retry settings save",
                              [weak = weak_from_this()](const std::stop_token& /*stop*/) {
                                if (const std::shared_ptr<SharedSettings> self = weak.lock()) {
                                  self->RetrySave();
                                }
                              });
  if (timer.valid()) {  // Refused once the shutdown began: ExitSave follows.
    retry_timer_ = timer;
  }
}

void SharedSettings::RetrySave() {
  const std::scoped_lock running(run_mutex_);
  bool unsaved = false;
  {
    const std::scoped_lock lock(mutex_);
    unsaved = unsaved_;
  }
  if (retry_timer_ && (!unsaved || --tries_left_ <= 0)) {
    retry_timer_->Cancel();  // Before the save, which can throw.
    retry_timer_.reset();
  } else if (!retry_timer_) {
    return;  // A run already due when the timer ended.
  }
  if (unsaved) {
    [[maybe_unused]] const Result<void> saved = SaveCurrent();  // Logged and reported there.
  }
}

workers::ReleaseWork SharedSettings::ExitSave() {
  // Not locked: a worker that outlived the join is still in its save.
  const std::unique_lock running(run_mutex_, std::try_to_lock);
  if (!running || context_.store == nullptr || context_.store->saving_disabled()) {
    return {};
  }
  const std::scoped_lock lock(mutex_);
  if (!dirty_ && !unsaved_) {
    return {};
  }
  return [save = context_.store->DetachedSave(current_)](LogSink& log) mutable {
    [[maybe_unused]] const Result<void> saved = save(log);  // Logged there.
  };
}

}  // namespace qi::services::detail
