#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>

#include "merger.h"
#include "qi/capture/record_channel.h"

namespace qi::capture::detail {

// The merge's loop body: takes records from both channels and stores what is due, a bounded part
// of each a turn, so a backlog on one side never keeps the other waiting long. One thread uses it.
class MergePump {
 public:
  // The records a turn takes from one channel, half of its kTurnRecords.
  static constexpr std::size_t kChannelRecords = 8192;
  static constexpr std::size_t kTurnRecords = kChannelRecords * kChannels;
  // The records a turn stores: more than it takes, so a backlog in the window shrinks.
  static constexpr std::size_t kTurnStores = 2 * kTurnRecords;
  // The command lines a turn reads: each queries a process.
  static constexpr std::size_t kTurnReads = 8;

  struct Turn {
    std::size_t taken = 0;
    bool emptied = false;       // Both channels.
    bool keys_due = false;      // Every record from before the open keys' read is here.
    bool gap_unmarked = false;  // The manifest channel dropped records since its last one.
    std::int64_t now = 0;       // The clock before the channels were read.
    bool idle = false;          // Nothing is left to do until more records come or time passes.
  };

  struct Channels {
    RecordChannel* kernel = nullptr;
    RecordChannel* manifest = nullptr;
  };

  // `now` gives the performance counter. All of them outlive the pump.
  MergePump(const Channels& channels, Merger& merger,
            const std::function<std::int64_t()>& now) noexcept
      : channels_(channels), merger_(&merger), now_(&now) {}

  Turn Run();

 private:
  // One channel's share of a turn. Until it is empty, records older than now can be queued: none
  // newer than the last one taken is safe to store.
  struct Taken {
    std::size_t records = 0;
    std::int64_t safe = std::numeric_limits<std::int64_t>::max();
  };

  [[nodiscard]] Taken Take(RecordChannel& channel, Channel which);

  Channels channels_;
  Merger* merger_;
  const std::function<std::int64_t()>* now_;
};

}  // namespace qi::capture::detail
