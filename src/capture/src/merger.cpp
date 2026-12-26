#include "merger.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "record_text.h"

namespace qi::capture::detail {
namespace {

constexpr std::int64_t kMillisecondsPerSecond = 1000;
// The least length of a command line that the kernel's Process record can have cut: 512 characters
// (build 20348) with a terminator. A whole one from here up costs one read.
constexpr std::size_t kCutCommandLine = 511;
constexpr unsigned kSlotBits = 32;
// A node of the asked reads' map: its key, value, next pointer and bucket.
constexpr std::size_t kAskedBytes = 4 * sizeof(std::uint64_t);

[[nodiscard]] std::wstring NameText(const HeldRecord& held) {
  return (held.record.flags & record_flag::kAnsiName) != 0 ? AnsiText(held.Bytes(Part::kName))
                                                           : Utf16Text(held.Bytes(Part::kName));
}

[[nodiscard]] std::wstring TextOf(const PartReader& parts, Part part) {
  std::vector<std::byte> bytes(parts.Size(part));
  if (!bytes.empty()) {
    parts.CopyTo(part, bytes);
  }
  return Utf16Text(bytes);
}

// The modules of a process and of the kernel, as they are.
class ProcessModules final : public ModuleSource {
 public:
  ProcessModules(const ProcessTracker& processes, const ProcessInstance& process) noexcept
      : processes_(&processes), process_(&process) {}

  [[nodiscard]] ModuleVersions Versions() const override {
    return processes_->VersionsOf(*process_);
  }
  [[nodiscard]] const ModuleInfo* ModuleAt(std::uint64_t address) const override {
    return processes_->ModuleAt(*process_, address);
  }

 private:
  const ProcessTracker* processes_;
  const ProcessInstance* process_;
};

}  // namespace

Merger::Merger(const MergeOptions& options, const OpenObjects& open,
               std::span<const KnownProcess> running, EventStore& store)
    : options_(options),
      window_(options.window_ms * options.frequency / kMillisecondsPerSecond),
      store_(&store),
      names_(options.names, open),
      open_keys_(options.await_open_keys, options.capture_thread),
      processes_(options.processes, window_, running),
      key_blocks_({.frequency = options.frequency,
                   .window = window_,
                   .awaits_rundown = options.await_open_keys}),
      filter_passes_(options.max_filter_threads) {}

void Merger::Add(Channel channel, const RawRecord& record, const PartReader& parts) {
  ++counters_.records;
  if (IsBlockRecord(record.operation)) {
    key_blocks_.ArrivedBlock(record, TextOf(parts, Part::kName));
    if (record.dropped_before == 0) {
      return;
    }
  }
  const std::uint32_t slot = held_.Add(channel, record, parts);
  HeldRecord& held = held_.At(slot);
  counters_.late += held.late ? 1U : 0U;
  held_.JoinStacks(slot);
  open_keys_.Arrived(channel, record);
  key_blocks_.Arrived(channel, held);
  const bool names_command_line = record.operation == Operation::kKernelProcessStart ||
                                  record.operation == Operation::kKernelProcessRundown;
  if (names_command_line && options_.command_lines != nullptr &&
      held.Bytes(Part::kDetail).size() >= kCutCommandLine * 2) {
    const std::uint64_t ticket = (std::uint64_t{++reads_asked_} << kSlotBits) | slot;
    held.cut = options_.command_lines->Ask(ticket, record.pid);
    if (held.cut) {
      asked_.insert_or_assign(slot, ticket);
    }
  }
  // It was loaded before the rundown came to it, and so for the rows before the record too.
  if (record.operation == Operation::kKernelImageRundown) {
    held.used = processes_.ListedAtStart(
        record.pid, {.base = record.key, .size = record.value, .path = NameText(held)});
  }
  counters_.peak_held = std::max(counters_.peak_held, held_.size());
  while (held_.size() > options_.max_held || held_.bytes() > options_.max_held_bytes) {
    ++counters_.early;
    ProcessFirst();
  }
}

bool Merger::Advance(std::int64_t now, MostRows most) {
  if (open_keys_.awaited()) {
    return false;
  }
  key_blocks_.LookAhead(now, containers_);
  for (std::uint32_t first = held_.First();
       first != kNoSlot && now - held_.At(first).record.time >= window_; first = held_.First()) {
    if (most.count == 0) {
      return true;
    }
    --most.count;
    ProcessFirst();
  }
  return false;
}

void Merger::TakeCommandLines() {
  if (options_.command_lines == nullptr) {
    return;
  }
  for (CommandLineReads::Answer& answer : options_.command_lines->Take()) {
    const auto slot = static_cast<std::uint32_t>(answer.ticket);
    const auto asked = asked_.find(slot);
    if (asked == asked_.end() || asked->second != answer.ticket) {
      continue;  // Its record is stored.
    }
    asked_.erase(asked);
    HeldRecord& held = held_.At(slot);
    held.cut = false;
    if (answer.line) {
      held_.SetJoined(held, std::move(answer.line->text));
      held.joined_create_time = answer.line->create_time;
    }
  }
}

bool Merger::Flush(std::size_t count) {
  key_blocks_.LookAheadToEnd(containers_);
  for (; count != 0 && held_.size() != 0; --count) {
    ProcessFirst();
  }
  return held_.size() != 0;
}

void Merger::TrailingGap(Channel channel, std::uint64_t dropped) {
  if (dropped != 0) {
    StoreMarker(channel, std::max(last_time_, std::int64_t{0}), dropped);
  }
}

MergeCounters Merger::Counters() const noexcept {
  MergeCounters counters = counters_;
  counters.names_evicted = names_.evicted() + key_blocks_.dropped();
  counters.processes_evicted = processes_.evicted();
  counters.modules_refused = processes_.modules_refused();
  counters.held = held_.size();
  counters.filter_threads_evicted = filter_passes_.evicted();
  counters.held_bytes = held_.bytes();
  return counters;
}

MergeBytes Merger::RetainedBytes() const noexcept {
  return {
      .window = held_.RetainedBytes() + (asked_.size() * kAskedBytes),
      .names = names_.RetainedBytes() + open_keys_.RetainedBytes() + key_blocks_.RetainedBytes(),
      .processes = processes_.RetainedBytes() + containers_.RetainedBytes(),
      .filter_passes = filter_passes_.RetainedBytes()};
}

void Merger::ProcessFirst() {
  const std::uint32_t slot = held_.First();
  HeldRecord& held = held_.At(slot);
  held_.TakeFirst();
  if (held.cut) {
    asked_.erase(slot);
  }
  open_keys_.Before(held.record.time, names_);
  if (held.record.dropped_before != 0) {
    StoreMarker(held.channel, held.record.time, held.record.dropped_before);
  }
  if (!held.used) {
    Join(held, slot);
  }
  open_keys_.Taken(held.record, held.Order(), names_);
  key_blocks_.Taken(held, containers_);
  last_time_ = std::max(last_time_, held.record.time);
  held_.Release(slot);
}

void Merger::Join(HeldRecord& held, std::uint32_t slot) {
  switch (held.record.operation) {
    case Operation::kFileOperationEnd:
      ++counters_.lone_ends;
      return;
    case Operation::kUserStack:
      ++counters_.lone_stacks;
      return;
    case Operation::kFileDeletePath:
    case Operation::kFileRenamePath:
    case Operation::kFileSetLinkPath:
      OnPath(held, slot);
      return;
    case Operation::kFileName:
    case Operation::kFileNameDelete:
    case Operation::kKernelFileName:
    case Operation::kKernelFileNameDelete:
    case Operation::kKernelFileCreate:
    case Operation::kKernelFileOperation:
    case Operation::kRegKeyName:
      OnName(held);
      return;
    case Operation::kKcbName:
    case Operation::kKcbNameDelete:
    case Operation::kKcbOperation:
      return;  // It is held for the marker of the gap before it only.
    case Operation::kProcessStart:
      OnProcessStart(held, slot);
      return;
    case Operation::kKernelProcessStart:
    case Operation::kKernelProcessRundown:
      OnKernelProcessStart(held);
      return;
    case Operation::kKernelImageRundown:
      processes_.Listed(
          processes_.At(held.record.pid, held.record.time),
          {.base = held.record.key, .size = held.record.value, .path = NameText(held)});
      return;
    case Operation::kKernelImageLoad:
      if (!held.late) {  // Its unload may have passed already.
        processes_.KernelLoaded(
            processes_.At(held.record.pid, held.record.time),
            {.base = held.record.key, .size = held.record.value, .path = NameText(held)});
      }
      return;
    case Operation::kKernelImageUnload:
      if (!held.late) {  // A newer image may be at its base already.
        processes_.KernelUnloaded(processes_.At(held.record.pid, held.record.time),
                                  held.record.key);
      }
      return;
    case Operation::kMapFile:
    case Operation::kUnmapFile:
      OnMap(held);
      return;
    case Operation::kFilterOperation:
      OnFilter(held);
      return;
    default:
      break;
  }
  switch (held.record.source) {
    case Source::kFile:
      OnFile(held, slot);
      return;
    case Source::kRegistry:
      OnRegistry(held);
      return;
    case Source::kNetwork:
      OnNetwork(held);
      return;
    default:
      OnProcess(held);
      return;
  }
}

void Merger::OnName(const HeldRecord& held) {
  const RawRecord& record = held.record;
  switch (record.operation) {
    case Operation::kFileNameDelete:
      names_.EraseFileKey(record.key, NameText(held), record.time);
      return;
    case Operation::kKernelFileNameDelete:
      names_.EraseFileKey(record.object, NameText(held), record.time);
      return;
    default:
      break;
  }
  if (held.late) {
    return;  // The delete or close that ended the name may have passed already.
  }
  switch (record.operation) {
    case Operation::kFileName:
      names_.SetFileKey(record.key, NameText(held), record.time);
      return;
    case Operation::kKernelFileName:
      names_.SetFileKey(record.object, NameText(held), record.time);
      return;
    case Operation::kKernelFileCreate:
      names_.SetFile(record.object, 0, NameText(held), record.time);
      return;
    case Operation::kKernelFileOperation:
      static_cast<void>(names_.File(record.object, record.key, true));
      return;
    case Operation::kRegKeyName:
      names_.SetKey(record.object, NameText(held), record.time);
      return;
    default:
      return;
  }
}

StoredEvent Merger::RowOf(const HeldRecord& held, EventKind kind) const {
  const RawRecord& record = held.record;
  StoredEvent row;
  row.time = record.time;
  row.tid = record.tid;
  row.kind = kind;
  row.value = record.value;
  row.value2 = record.value2;
  row.size = record.size;
  row.info = record.info;
  row.info2 = record.info2;
  row.status = record.status;
  row.flags = static_cast<std::uint8_t>(
      ((record.flags & record_flag::kHasStatus) != 0 ? event_flag::kHasStatus : 0U) |
      (held.late ? event_flag::kLate : 0U));
  return row;
}

void Merger::Store(const HeldRecord& held, StoredEvent row, const ProcessInstance& process,
                   std::wstring_view path, std::wstring_view detail) {
  if (row.time < first_time_ || open_keys_.OwnRead(held.record)) {
    return;
  }
  if (process.start < gap_ && gap_ <= row.time) {
    row.flags |= event_flag::kNameBeforeGap;
  }
  row.flags |= process.info.command_line_cut ? event_flag::kCutCommandLine : std::uint8_t{0};
  ReadStack(held.Bytes(Part::kStack), addresses_);
  if (held.stack_match != 0 && !addresses_.empty()) {
    row.flags |= event_flag::kHalfStack;
    ++counters_.half_stacks;
  }
  const ProcessModules modules(processes_, process);
  store_->Append({.fields = row,
                  .process = &process.info,
                  .path = path,
                  .detail = detail,
                  .stack = {.addresses = addresses_, .modules = &modules}});
}

void Merger::StoreNamed(const HeldRecord& held, StoredEvent row, const EventNames::Found& found,
                        std::wstring_view detail) {
  if (found.name && found.time < gap_) {
    row.flags |= event_flag::kNameBeforeGap;
  }
  Store(held, row, processes_.At(held.record.pid, row.time),
        found.name ? std::wstring_view(*found.name) : std::wstring_view(), detail);
}

void Merger::StoreMarker(Channel channel, std::int64_t time, std::uint64_t dropped) {
  gap_ = std::max(gap_, time);
  processes_.Gap(gap_);
  if (time < first_time_) {
    return;
  }
  store_->Append({.fields = {.time = time,
                             .value = dropped,
                             .info = static_cast<std::uint32_t>(channel),
                             .kind = EventKind::kDropped}});
}

}  // namespace qi::capture::detail
