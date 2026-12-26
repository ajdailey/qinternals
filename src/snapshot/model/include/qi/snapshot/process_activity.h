#pragma once

#include <cstdint>
#include <map>
#include <optional>

#include "qi/common/process_key.h"

namespace qi::snapshot {

// One process's network traffic since the counters session started. Rates are bytes per second over
// the session's last rate interval.
struct TrafficCounts {
  std::uint64_t bytes_sent = 0;
  std::uint64_t bytes_received = 0;
  std::uint64_t send_rate = 0;
  std::uint64_t receive_rate = 0;
  std::uint64_t rated_from = 0;  // FILETIME of the rates' earliest byte; 0 when they are 0.

  [[nodiscard]] std::uint64_t rate() const noexcept { return send_rate + receive_rate; }

  friend bool operator==(const TrafficCounts&, const TrafficCounts&) = default;
};

// One process's transfers from and to the physical disks, as TrafficCounts.
struct DiskCounts {
  std::uint64_t bytes_read = 0;
  std::uint64_t bytes_written = 0;
  std::uint64_t read_rate = 0;
  std::uint64_t write_rate = 0;
  std::uint64_t rated_from = 0;

  [[nodiscard]] std::uint64_t rate() const noexcept { return read_rate + write_rate; }

  friend bool operator==(const DiskCounts&, const DiskCounts&) = default;
};

// What a counters session counted for each PID it saw: a column of the Processes tab. The totals of
// a PID used again hold both processes' bytes. Immutable once published.
template <typename Counts>
struct ProcessActivity {
  // How far past `published` a create time is still compared: a process can start after the table.
  static constexpr std::uint64_t kLatestStart = 60 * std::uint64_t{10'000'000};

  std::map<std::uint32_t, Counts> by_pid{};
  std::uint64_t published = 0;  // FILETIME, on the clock of `rated_from`.
  bool rates_known = true;      // False until the session's first rate interval has ended.

  // The rate of `process`, both directions; nullopt when the session counted nothing for its PID. A
  // PID used again starts at 0: a rate with bytes from before the process was created is another
  // process's, in part or all. A create time of 0, or later than kLatestStart after `published`, is
  // unknown and compares with nothing: when the system clock is set back, a running process keeps
  // its create time (assumed).
  [[nodiscard]] std::optional<std::uint64_t> RateOf(const ProcessKey& process) const {
    const auto found = by_pid.find(process.pid);
    if (found == by_pid.end()) {
      return std::nullopt;
    }
    const Counts& counts = found->second;
    const bool known = process.create_time != 0 && process.create_time <= published + kLatestStart;
    const bool earlier = counts.rated_from != 0 && counts.rated_from < process.create_time;
    return known && earlier ? 0 : counts.rate();
  }
};

using ProcessTraffic = ProcessActivity<TrafficCounts>;  // The Network column.
using ProcessDisk = ProcessActivity<DiskCounts>;        // The Disk column.

}  // namespace qi::snapshot
