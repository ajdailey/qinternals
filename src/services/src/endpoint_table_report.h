#pragma once

#include <array>
#include <mutex>

#include "qi/common/log_sink.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::services::detail {

// Logs the endpoint tables that fail. Thread-safe: the watch and Refresh Now take snapshots at
// once.
class TableReport {
 public:
  explicit TableReport(LogSink& log) : log_(&log) {}

  // A one-shot snapshot (Take): each failed table at DEBUG; the watch's state is left alone.
  void NoteTaken(const snapshot::EndpointSnapshot& taken);
  // A watch snapshot: a table that starts failing at WARN, one that reads again at INFO; one line
  // per change, not one per snapshot.
  void NoteWatched(const snapshot::EndpointSnapshot& taken);

 private:
  LogSink* log_;
  std::mutex mutex_;  // Guards failing_.
  std::array<bool, snapshot::kEndpointFamilyCount> failing_{};
};

}  // namespace qi::services::detail
