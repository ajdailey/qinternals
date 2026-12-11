#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>

#include "qi/common/expected.h"
#include "qi/services/shell_services.h"
#include "qi/settings/settings.h"

namespace qi::services::detail {

// The settings value the services change, and the one save in flight. Saves run one at a time: a
// change while a save runs marks the value dirty, and the running task saves again. Without a
// store, nothing is saved and every flush succeeds.
class SharedSettings : public std::enable_shared_from_this<SharedSettings> {
 public:
  SharedSettings(ShellContext context, settings::Settings initial);

  [[nodiscard]] settings::Settings current() const;
  // Applies `change` and saves the result on the I/O pool, also when the shutdown starts before the
  // save ran (AtStop::kRun). Called on any thread.
  void Change(const std::function<settings::Settings(const settings::Settings&)>& change);
  // Worker: Change, with the save on this thread once the shutdown refuses new tasks.
  void ChangeOnWorker(const std::function<settings::Settings(const settings::Settings&)>& change);
  // Worker: SettingsService::Flush's contract, after a save in progress; ERROR_CANCELLED when
  // `stop` is requested before that save ends.
  [[nodiscard]] Result<void> Flush(const std::stop_token& stop);

 private:
  // Change; false when the shutdown refused the save.
  [[nodiscard]] bool ChangeAndQueue(
      const std::function<settings::Settings(const settings::Settings&)>& change);
  // Worker: saves until no choice is left; saving_ is false on every exit, a throw included.
  void SaveDirty();
  // Under run_mutex_: one write of the newest settings. A failure is logged and leaves unsaved_
  // set, a throw included.
  [[nodiscard]] Result<void> SaveCurrent();

  ShellContext context_;
  // Held by the write in progress, so that two never overlap and the last one has the newest
  // settings. Taken before mutex_.
  std::timed_mutex run_mutex_;
  mutable std::mutex mutex_;  // Guards the members below; held for no call.
  settings::Settings current_;
  bool dirty_ = false;    // A choice no write has taken yet.
  bool unsaved_ = false;  // The last write failed, and a flush can still report or repair it.
  bool saving_ = false;   // The save task is queued or running.
};

}  // namespace qi::services::detail
