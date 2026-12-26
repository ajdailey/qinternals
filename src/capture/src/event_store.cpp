#include "qi/capture/event_store.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace qi::capture {
namespace {

constexpr std::size_t kDefaultCap = std::size_t{1} << 30;
constexpr std::uint64_t kMemoryShare = 8;
// A segment's tables past this share of the limit end the segment.
constexpr std::size_t kTableShare = 4;
// A segment starts with the last one's index size within this share of the limit: past it the index
// would take the room of rows.
constexpr std::size_t kIndexShare = 16;
// The index of stack parts takes at most this share of the limit.
constexpr std::size_t kStackIndexShare = 32;

void Add(StoreBytes& to, const StoreBytes& bytes) noexcept {
  to.strings += bytes.strings;
  to.processes += bytes.processes;
  to.modules += bytes.modules;
  to.frames += bytes.frames;
}

void Subtract(StoreBytes& from, const StoreBytes& bytes) noexcept {
  from.strings -= bytes.strings;
  from.processes -= bytes.processes;
  from.modules -= bytes.modules;
  from.frames -= bytes.frames;
}

}  // namespace

StoreLimits DefaultStoreLimits(std::uint64_t physical_bytes) noexcept {
  return {.bytes = static_cast<std::size_t>(
              std::min<std::uint64_t>(physical_bytes / kMemoryShare, kDefaultCap))};
}

ProcessRow EventRow::Process() const {
  const ProcessRow* row =
      event_.kind != EventKind::kDropped ? segment_->processes.Find(event_.process) : nullptr;
  return row != nullptr ? *row : ProcessRow{};
}

std::vector<FrameRow> EventRow::Frames() const {
  std::vector<std::uint32_t> numbers;
  FrameNumbers(numbers);
  std::vector<FrameRow> rows;
  rows.reserve(numbers.size());
  for (const std::uint32_t number : numbers) {
    rows.push_back(Frame(number));
  }
  return rows;
}

FrameRow EventRow::Frame(std::uint32_t number) const {
  const FrameRow* row = segment_->frames.Find(number);
  return row != nullptr ? *row : FrameRow{};
}

std::optional<ModuleRow> EventRow::Module(std::uint32_t module) const {
  const ModuleRow* row = module != kNoModule ? segment_->modules.Find(module) : nullptr;
  return row != nullptr ? std::optional<ModuleRow>(*row) : std::nullopt;
}

StoreView::StoreView(std::shared_ptr<const Catalog> catalog) : catalog_(std::move(catalog)) {
  if (catalog_) {
    const std::vector<StoredChunk>& chunks = catalog_->chunks;
    end_ = chunks.empty() ? catalog_->next : chunks.back().first + chunks.back().chunk->published();
  }
}

std::uint64_t StoreView::first() const noexcept {
  return catalog_ && !catalog_->chunks.empty() ? catalog_->chunks.front().first : end_;
}

std::optional<EventRow> StoreView::At(std::uint64_t number) const {
  if (number < first() || number >= end_) {
    return std::nullopt;
  }
  const StoredChunk& entry =
      *std::prev(std::ranges::upper_bound(catalog_->chunks, number, {}, &StoredChunk::first));
  return EventRow(entry.chunk->At(static_cast<std::uint32_t>(number - entry.first)), *entry.chunk,
                  *entry.segment);
}

EventStore::EventStore(const StoreLimits& limits) : limits_(limits) {
  // A chunk holds at least one row with the longest stack.
  limits_.chunk_bytes =
      std::max(limits_.chunk_bytes, sizeof(StoredEvent) + (kMaxFrames * sizeof(std::uint32_t)));
  limits_.bytes = std::max({limits_.bytes, StoreLimits::kMinimumBytes,
                            limits_.chunk_bytes * StoreLimits::kMinimumChunks});
  limits_.segment_chunks = std::max<std::size_t>(limits_.segment_chunks, 1);
  StartSegment();
  Publish();
}

void EventStore::Append(const EventDraft& draft) {
  DraftStack stack = draft.stack;
  stack.addresses = stack.addresses.first(std::min(stack.addresses.size(), kMaxFrames));
  if (!writer_->HasRoom(stack.addresses.size()) ||
      writer_->RetainedBytes().Total() > limits_.bytes / kTableShare) {
    StartSegment();
  } else if (!chunks_.back().chunk->Fits(stack.addresses.size())) {
    if (segments_.back().chunks >= limits_.segment_chunks) {
      StartSegment();
    } else {
      StartChunk();
    }
  }
  const StoredEvent row = writer_->Row(draft);
  const std::span<const std::uint32_t> frames = writer_->Stack(stack);
  const bool released = RetainedBytes().Total() > limits_.bytes && chunks_.size() > 1;
  while (RetainedBytes().Total() > limits_.bytes && chunks_.size() > 1) {
    ReleaseOldest();
  }
  if (released) {
    Publish();
  }
  chunks_.back().chunk->Append(row, frames);
  ++next_;
  if (row.kind == EventKind::kDropped) {
    ++chunks_.back().markers;
  } else {
    stored_.fetch_add(1, std::memory_order_release);
  }
}

StoreBytes EventStore::RetainedBytes() const noexcept {
  StoreBytes bytes = full_;
  const StoreBytes filling = writer_->RetainedBytes();
  Add(bytes, filling);
  bytes.indexes = filling.indexes;
  bytes.chunks = chunks_.size() * limits_.chunk_bytes;
  return bytes;
}

StoreView EventStore::View() const { return StoreView(catalog_.load(std::memory_order_acquire)); }

void EventStore::StartSegment() {
  const std::size_t frames = writer_ ? writer_->frames() : 0;
  if (writer_) {
    segments_.back().bytes = writer_->RetainedBytes();
    Add(full_, segments_.back().bytes);
  }
  writer_ = std::make_unique<SegmentWriter>(
      frames, SegmentWriter::IndexLimits{.reserved = limits_.bytes / kIndexShare,
                                         .stack_parts = limits_.bytes / kStackIndexShare});
  segments_.emplace_back();
  StartChunk();
}

void EventStore::StartChunk() {
  chunks_.push_back({.first = next_,
                     .markers = 0,
                     .chunk = std::make_shared<EventChunk>(limits_.chunk_bytes),
                     .segment = writer_->segment()});
  ++segments_.back().chunks;
  Publish();
}

void EventStore::ReleaseOldest() {
  const Chunk& oldest = chunks_.front();
  discarded_.fetch_add(oldest.chunk->published() - oldest.markers, std::memory_order_release);
  chunks_.pop_front();
  if (--segments_.front().chunks == 0) {
    Subtract(full_, segments_.front().bytes);
    segments_.pop_front();
  }
}

void EventStore::Publish() {
  auto catalog = std::make_shared<StoreView::Catalog>();
  catalog->discarded = discarded_.load(std::memory_order_relaxed);
  catalog->chunks.reserve(chunks_.size());
  for (const Chunk& chunk : chunks_) {
    catalog->chunks.push_back(
        {.first = chunk.first, .chunk = chunk.chunk, .segment = chunk.segment});
  }
  catalog_.store(std::shared_ptr<const StoreView::Catalog>(std::move(catalog)),
                 std::memory_order_release);
}

}  // namespace qi::capture
