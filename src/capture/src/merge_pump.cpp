#include "merge_pump.h"

#include <algorithm>
#include <cstdint>
#include <utility>

#include "qi/capture/raw_record.h"

namespace qi::capture::detail {

MergePump::Turn MergePump::Run() {
  const std::int64_t now = (*now_)();  // Before the channels are read.
  // Without one, the marker of every gap up to `now` is queued.
  const bool gap_unmarked = channels_.manifest->TrailingGap() != 0;
  for (const auto& [channel, which] : {std::pair(channels_.kernel, Channel::kKernel),
                                       std::pair(channels_.manifest, Channel::kManifest)}) {
    if (channel->TrailingGap() != 0) {
      merger_->MissingUpTo(which, now);
    }
  }
  const Taken kernel = Take(*channels_.kernel, Channel::kKernel);
  const Taken manifest = Take(*channels_.manifest, Channel::kManifest);
  Turn turn{.taken = kernel.records + manifest.records,
            .emptied = kernel.records < kChannelRecords && manifest.records < kChannelRecords};
  // Before the stores: a record stored first keeps its cut command line.
  const bool cut = merger_->ReadCommandLines(kTurnReads);
  const std::int64_t safe = std::min({now, kernel.safe, manifest.safe});
  turn.now = now;
  turn.gap_unmarked = gap_unmarked;
  turn.keys_due = !gap_unmarked && merger_->OpenKeysDue(safe);
  const bool due = merger_->Advance(safe, {.count = kTurnStores});
  turn.idle = turn.emptied && !cut && !due;
  return turn;
}

MergePump::Taken MergePump::Take(RecordChannel& channel, Channel which) {
  Taken taken;
  std::int64_t last = 0;
  const auto add = [&](const RawRecord& record, const PartReader& parts) {
    last = record.time;
    merger_->Add(which, record, parts);
  };
  while (taken.records < kChannelRecords && channel.TryPop(add)) {
    ++taken.records;
  }
  if (taken.records == kChannelRecords) {
    taken.safe = last;
  }
  return taken;
}

}  // namespace qi::capture::detail
