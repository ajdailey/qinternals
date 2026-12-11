#include "shared_settings.h"

#include <wil/resource.h>

#include <chrono>
#include <expected>
#include <format>
#include <functional>
#include <mutex>
#include <stop_token>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/log/log.h"
#include "qi/services/operation.h"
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

SharedSettings::SharedSettings(ShellContext context, settings::Settings initial)
    : context_(std::move(context)), current_(std::move(initial)) {}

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
  if (!saved && context_.store->saving_disabled()) {
    const std::scoped_lock lock(mutex_);
    unsaved_ = false;  // Reported here; no later write can save it.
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
      continue;  // Logged; a flush or a later change saves again.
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
  } else if (!context_.store->saving_disabled()) {  // Else the store logged it.
    context_.log->Write(LogLevel::kWarn, L"services",
                        std::format(L"settings not saved: {}", saved.error().ToString()));
  }
  return saved;
}

}  // namespace qi::services::detail
