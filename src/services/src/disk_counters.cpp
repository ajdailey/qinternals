#include "disk_counters.h"

#include <cstdint>
#include <memory>
#include <mutex>

#include "event_rates.h"
#include "qi/etw/kernel_disk.h"
#include "qi/native/performance_clock.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services::detail {

DiskCounters::DiskCounters(const native::PerformanceClock& clock)
    : interval_(clock),
      processes_({.out = &snapshot::DiskCounts::bytes_written,
                  .in = &snapshot::DiskCounts::bytes_read,
                  .out_rate = &snapshot::DiskCounts::write_rate,
                  .in_rate = &snapshot::DiskCounts::read_rate,
                  .rated_from = &snapshot::DiskCounts::rated_from}) {}

void DiskCounters::StartRates(std::int64_t now) {
  const std::scoped_lock lock(mutex_);
  interval_.Start(now);
}

void DiskCounters::Add(const etw::DiskEvent& event, std::int64_t timestamp) {
  const bool write = event.direction == etw::DiskDirection::kWrite;
  const ByteFlow bytes{.out = write ? event.size : 0U, .in = write ? 0U : event.size};
  const std::scoped_lock lock(mutex_);
  processes_.Add(event.pid, interval_, timestamp, bytes);
}

std::shared_ptr<const snapshot::ProcessDisk> DiskCounters::Publish(
    const native::PerformanceClock& now) {
  auto disk = std::make_shared<snapshot::ProcessDisk>();
  const std::scoped_lock lock(mutex_);
  interval_.Advance(now.counter);
  disk->by_pid = processes_.Publish(interval_, now);
  disk->published = now.system_time;
  disk->rates_known = interval_.known();
  return disk;
}

}  // namespace qi::services::detail
