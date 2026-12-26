// The capture's part in naming the keys that were open at its start.

#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string_view>
#include <utility>

#include "capture_run.h"
#include "merge_pump.h"
#include "qi/common/error.h"
#include "qi/common/log_sink.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorCancelled = 1223;

}  // namespace

Result<void> Capture::Shared::HandOverOpenKeys(const std::stop_token& stop) {
  // Before the read: that one opens keys of its own.
  KeyBlockNames blocks = sessions->ReadKeyBlocks(stop);
  OpenKeys keys = sessions->ReadOpenKeys(stop);
  const bool stopped = stop.stop_requested();
  if (!stopped && keys.end == 0) {  // The read threw.
    keys.end = environment.now();
  }
  const std::scoped_lock lock(mutex);
  if (stopped && merge_error == 0) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"start of the capture"));
  }
  orders.key_blocks = std::move(blocks);
  orders.open_keys = std::move(keys);
  changed.notify_all();
  return {};
}

void Capture::Shared::SettleKeys(Run& run, detail::Merger& merger,
                                 const detail::MergePump::Turn& turn) {
  if (!run.stopping && phase.load() == CapturePhase::kStopping) {
    run.stopping = turn.now;
  }
  if (turn.keys_due) {
    // The last poll can be older than the read.
    if (const std::optional<LossCounts> losses = sessions->TryPollLosses()) {
      merger.SettleOpenKeys(LostWithoutMarker(*losses) ? kEventsLost : std::wstring_view());
      return;
    }
  }
  // By the clock: with a backlog the time of the records taken stands far behind it.
  if (!merger.OpenKeysOverdue(turn.now, run.stopping)) {
    return;
  }
  if (turn.keys_due) {
    merger.SettleOpenKeys(L"the losses could not be read in time");
  } else if (!merger.OpenKeysOverdue(turn.now, std::nullopt)) {
    merger.SettleOpenKeys(L"the stop still waited for events");
  } else if (turn.gap_unmarked) {
    merger.SettleOpenKeys(L"events were dropped, and none came after them in time");
  } else if (!turn.emptied) {
    merger.SettleOpenKeys(L"the events waiting were not all read in time");
  } else {
    merger.SettleOpenKeys(L"no event from 2 s after the read came in time");
  }
}

void Capture::Shared::LogOpenKeys(detail::Merger& merger) const {
  const std::optional<detail::SettledKeys> settled = merger.TakeSettledKeys();
  if (settled && log->Enabled(LogLevel::kInfo)) {
    log->Write(LogLevel::kInfo, L"capture",
               settled->none_for.empty()
                   ? std::format(L"open registry keys: {} of {} named, {} more could not be read",
                                 settled->named, settled->read, settled->refused)
                   : std::format(L"open registry keys: none named, {}", settled->none_for));
  }
}

void Capture::Shared::LogKeyBlocks(const detail::Merger& merger) const {
  if (log->Enabled(LogLevel::kInfo)) {
    const detail::KeyBlockCounts counts = merger.key_block_counts();
    log->Write(
        LogLevel::kInfo, L"capture",
        std::format(L"registry keys: {} names from the start's rundown, {} keys without a "
                    L"name for their two control blocks, {} with another whole name than their "
                    L"control block's, {} processes marked as a Windows container's, {} "
                    L"names refused or restarts at a bound",
                    counts.rundown, counts.two_blocks, counts.differing, counts.containers,
                    counts.dropped));
  }
}

}  // namespace qi::capture
