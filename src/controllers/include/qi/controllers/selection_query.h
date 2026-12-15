#pragma once

#include <cstdint>
#include <optional>

#include "qi/common/process_key.h"

namespace qi::controllers {

// When a lower pane controller queries the selected process, which it runs view-bound and
// continuous. While the pane is visible, a query is due when the selection changes, and when the
// process's change mark in a later snapshot differs from the one at the last query, once the rest
// after that query has passed. The rest lasts as many snapshots as arrived during the query, plus
// one, so it is at least as long as the query took and the pane's queries run at most half the
// time. One query runs at a time; a change during it waits. Hidden, nothing is due.
class SelectionQuery {
 public:
  // The selected process in one process snapshot.
  struct Target {
    std::optional<ProcessKey> process;
    std::uint64_t snapshot = 0;         // ProcessesState::snapshot.
    std::optional<std::uint64_t> mark;  // A figure that moves when what the pane lists changes.

    friend bool operator==(const Target&, const Target&) = default;
  };
  enum class Followed : std::uint8_t {
    kNothing,       // The target is the one followed already.
    kSameProcess,   // A later snapshot of the process.
    kOtherProcess,  // The query in flight and the rows shown are of another process.
  };

  Followed Follow(const Target& target);
  // False when the pane already was or was not visible.
  bool SetVisible(bool visible);

  // The process to query now; nullopt for none.
  [[nodiscard]] std::optional<ProcessKey> Due() const;
  // A query of the process followed is about to start; Started once it has, so after a throw in
  // between the next change starts one.
  void Starting() { queried_ = wanted_; }
  void Started() noexcept { querying_ = true; }
  void Ended();
  // The query that ended was canceled: its rows are not shown, so the process is due again.
  void Forget() { queried_.reset(); }
  void Stop() noexcept { querying_ = false; }

  // The process followed, and that of the rows shown or arriving.
  [[nodiscard]] const std::optional<ProcessKey>& process() const noexcept {
    return wanted_.process;
  }
  [[nodiscard]] std::optional<ProcessKey> queried() const {
    return queried_ ? queried_->process : std::nullopt;
  }

 private:
  Target wanted_;
  std::optional<Target> queried_;
  std::uint64_t rest_until_ = 0;  // A query of the same process starts after this snapshot.
  bool visible_ = false;
  bool querying_ = false;
};

// Whether a row of `row`'s process is one of `process`: the PID, and the create time where both
// are known. A process that reused the PID is another.
[[nodiscard]] inline bool SameProcess(const ProcessKey& row, const ProcessKey& process) noexcept {
  return row.pid == process.pid && (row.create_time == 0 || process.create_time == 0 ||
                                    row.create_time == process.create_time);
}

}  // namespace qi::controllers
