#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>

#include "qi/common/expected.h"
#include "qi/services/settings_service.h"
#include "qi/services/shell_services.h"
#include "qi/settings/settings.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {

inline constexpr std::chrono::milliseconds kSaveRetryPeriod{10000};

// The tries after a choice that was not saved, on a timer that then ends: an idle program is not
// woken for good.
struct SaveRetries {
  std::chrono::milliseconds period = kSaveRetryPeriod;
  int tries = 3;
};

// The settings value the services change, and the one save in flight. Saves run one at a time: a
// change while a save runs marks the value dirty, and the running task saves again. A choice whose
// save fails stays: SaveRetries' tries, the next change, a flush and the exit write it, unless
// the store saves nothing for the run. Without a store, nothing is saved and every flush succeeds.
class SharedSettings : public std::enable_shared_from_this<SharedSettings> {
 public:
  SharedSettings(ShellContext context, settings::Settings initial, SaveRetries retries = {});

  // `listener` gets what SettingsService::WatchSaves delivers, on the thread of the save, which
  // must not call back. Before the first change.
  void SetSaveListener(std::function<void(const SaveState&)> listener);

  [[nodiscard]] settings::Settings current() const;
  // Applies `change` and saves the result on the I/O pool, also when the shutdown starts before the
  // save ran (AtStop::kRun). Called on any thread.
  void Change(const std::function<settings::Settings(const settings::Settings&)>& change);
  // Worker: Change, with the save on this thread once the shutdown refuses new tasks.
  void ChangeOnWorker(const std::function<settings::Settings(const settings::Settings&)>& change);
  // Worker: SettingsService::Flush's contract, after a save in progress; ERROR_CANCELLED when
  // `stop` is requested before that save ends.
  [[nodiscard]] Result<void> Flush(const std::stop_token& stop);
  // The shutdown, once the workers are joined: one more save of a choice that is not in the file;
  // none when there is nothing to save. Does no file work itself; the save uses nothing of this
  // object, the store or the location, and tells the listener nothing.
  [[nodiscard]] workers::ReleaseWork ExitSave();

 private:
  // Change; false when the shutdown refused the save.
  [[nodiscard]] bool ChangeAndQueue(
      const std::function<settings::Settings(const settings::Settings&)>& change);
  // Worker: saves until no choice is left; saving_ is false on every exit, a throw included.
  void SaveDirty();
  // Under run_mutex_: one write of the newest settings. A failure, a throw included, leaves
  // unsaved_ set; the store logs it.
  [[nodiscard]] Result<void> SaveCurrent();
  // Under run_mutex_: tells the listener of a change of `saved` or of what it lasts for.
  void Report(const Result<void>& saved);
  // Under run_mutex_, after a failed save: SaveRetries' tries from now on.
  void Retry();
  // Worker: one of them. The last one ends the timer, as one that finds the choice saved.
  void RetrySave();

  ShellContext context_;
  SaveRetries retries_;
  std::function<void(const SaveState&)> listener_;
  // Held by the write in progress, so that two never overlap and the last one has the newest
  // settings. Taken before mutex_.
  std::timed_mutex run_mutex_;
  // Under run_mutex_: the tries left and their timer, and the failure last reported, by whether it
  // lasts for the run; none while saves succeed.
  int tries_left_ = 0;
  std::optional<workers::TimerHandle> retry_timer_;
  std::optional<bool> reported_;
  mutable std::mutex mutex_;  // Guards the members below; held for no call.
  settings::Settings current_;
  bool dirty_ = false;    // A choice no write has taken yet.
  bool unsaved_ = false;  // The last write failed, and a flush can still report or repair it.
  bool saving_ = false;   // The save task is queued or running.
};

}  // namespace qi::services::detail
