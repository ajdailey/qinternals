#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

#include "qi/workers/workers.h"

namespace qi::ui::test {

// Holds every worker of `pool` until Open or destruction, so a task submitted meanwhile waits.
// With `gui_threads`, each held worker first becomes a GUI thread (IsGUIThread(TRUE)).
class PoolGate {
 public:
  PoolGate(workers::Workers& workers, workers::Pool pool, bool gui_threads = false)
      : threads_(pool == workers::Pool::kIo
                     ? workers::Config{}.io_threads
                     : std::max<std::size_t>(std::thread::hardware_concurrency(), 1)) {
    for (std::size_t i = 0; i < threads_; ++i) {
      static_cast<void>(workers.Submit(
          pool, L"mock gate", [state = state_, gui_threads](const std::stop_token& stop) {
            if (gui_threads) {
              static_cast<void>(IsGUIThread(TRUE));
            }
            ++state->started;
            std::unique_lock lock(state->mutex);
            static_cast<void>(state->opened.wait(lock, stop, [&state] { return state->open; }));
          }));
    }
  }
  PoolGate(const PoolGate&) = delete;
  PoolGate& operator=(const PoolGate&) = delete;
  PoolGate(PoolGate&&) = delete;
  PoolGate& operator=(PoolGate&&) = delete;
  ~PoolGate() { Open(); }

  void Open() {
    {
      const std::scoped_lock lock(state_->mutex);
      state_->open = true;
    }
    state_->opened.notify_all();
  }
  // True once every worker of the pool holds.
  [[nodiscard]] bool holding() const { return std::cmp_equal(state_->started.load(), threads_); }
  [[nodiscard]] std::size_t threads() const noexcept { return threads_; }

 private:
  // Shared with the tasks, which can outlive the gate.
  struct State {
    std::mutex mutex;
    std::condition_variable_any opened;
    bool open = false;
    std::atomic<int> started{0};
  };
  std::size_t threads_;
  std::shared_ptr<State> state_ = std::make_shared<State>();
};

}  // namespace qi::ui::test
