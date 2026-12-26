#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/event_chunk.h"
#include "qi/capture/event_segment.h"

namespace qi::capture {

inline constexpr std::size_t kEventChunkBytes = std::size_t{1} << 20;
// A stack is cut here.
inline constexpr std::size_t kMaxFrames = 256;

struct StoreLimits {
  static constexpr std::size_t kMinimumChunks = 8;
  static constexpr std::size_t kMinimumBytes = std::size_t{8} << 20;
  static constexpr std::size_t kSegmentChunks = 32;

  std::size_t bytes = 0;  // Raised to kMinimumBytes and to kMinimumChunks chunks.
  std::size_t chunk_bytes = kEventChunkBytes;
  std::size_t segment_chunks = kSegmentChunks;  // At most this many chunks share an EventSegment.
};

// The default limit: an eighth of the physical memory, at most 1 GiB.
[[nodiscard]] StoreLimits DefaultStoreLimits(std::uint64_t physical_bytes) noexcept;

// One stored row with the tables its ids name. Valid while the StoreView it came from is.
class EventRow {
 public:
  EventRow(const StoredEvent& event, const EventChunk& chunk, const EventSegment& segment) noexcept
      : event_(event), chunk_(&chunk), segment_(&segment) {}

  [[nodiscard]] const StoredEvent& event() const noexcept { return event_; }
  [[nodiscard]] std::wstring_view Path() const { return Text(event_.path); }
  [[nodiscard]] std::wstring_view Detail() const { return Text(event_.detail); }
  [[nodiscard]] std::wstring_view Text(StringId id) const { return segment_->strings.Text(id); }
  // A row with PID 0 and no names for a marker.
  [[nodiscard]] ProcessRow Process() const;
  // The segment's tables, whose rows have one meaning for every row of the segment.
  [[nodiscard]] const EventSegment& segment() const noexcept { return *segment_; }
  [[nodiscard]] std::vector<FrameRow> Frames() const;
  // Sets `to` to the frame rows of the stack.
  void FrameNumbers(std::vector<std::uint32_t>& to) const { chunk_->FramesOf(event_, to); }
  [[nodiscard]] FrameRow Frame(std::uint32_t number) const;
  // nullopt for kNoModule.
  [[nodiscard]] std::optional<ModuleRow> Module(std::uint32_t module) const;

 private:
  StoredEvent event_;
  const EventChunk* chunk_;
  const EventSegment* segment_;
};

// A chunk of a StoreView, whose first row has number `first`.
struct StoredChunk {
  std::uint64_t first = 0;
  std::shared_ptr<const EventChunk> chunk{};
  std::shared_ptr<const EventSegment> segment{};
};

// The rows stored when EventStore::View was called, or those of a capture file: first() up to
// end(), by their number since the store began. It keeps its chunks and their tables alive past
// their release from the store.
class StoreView {
 public:
  // The chunks in order, each beginning where the one before ends, and the events released before
  // them.
  struct Catalog {
    std::vector<StoredChunk> chunks{};
    std::uint64_t discarded = 0;
    std::uint64_t next = 0;  // Of no chunks: the number the next row would have.
  };

  StoreView() = default;
  explicit StoreView(std::shared_ptr<const Catalog> catalog);

  [[nodiscard]] std::uint64_t first() const noexcept;
  [[nodiscard]] std::uint64_t end() const noexcept { return end_; }
  // EventStore::Discarded when the oldest of the rows was first().
  [[nodiscard]] std::uint64_t discarded() const noexcept {
    return catalog_ ? catalog_->discarded : 0;
  }
  // Row `number`; nullopt outside first() to end().
  [[nodiscard]] std::optional<EventRow> At(std::uint64_t number) const;

 private:
  std::shared_ptr<const Catalog> catalog_;
  std::uint64_t end_ = 0;
};

// The capture's rows in append-only chunks: a ring by bytes. One thread appends; any thread reads
// through View, and neither waits for the other. Past the limit the oldest chunk is released and
// its rows are counted Discarded; a view that holds it keeps it.
class EventStore {
 public:
  explicit EventStore(const StoreLimits& limits);

  // Appender.
  void Append(const EventDraft& draft);
  // Appender: the bytes of the chunks and tables in the ring. Released ones that a view still holds
  // are not counted.
  [[nodiscard]] StoreBytes RetainedBytes() const noexcept;

  // Any thread.
  [[nodiscard]] StoreView View() const;
  // Any thread: rows stored so far and rows released, gap markers left out of both.
  [[nodiscard]] std::uint64_t Stored() const noexcept {
    return stored_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t Discarded() const noexcept {
    return discarded_.load(std::memory_order_acquire);
  }
  [[nodiscard]] const StoreLimits& limits() const noexcept { return limits_; }

 private:
  struct Segment {
    std::size_t chunks = 0;  // In the ring.
    StoreBytes bytes;        // Its tables', once it is full.
  };
  struct Chunk {
    std::uint64_t first = 0;
    std::uint32_t markers = 0;
    std::shared_ptr<EventChunk> chunk;
    std::shared_ptr<const EventSegment> segment;
  };

  void StartSegment();
  void StartChunk();
  void ReleaseOldest();
  void Publish();

  StoreLimits limits_;
  // The appender's.
  std::unique_ptr<SegmentWriter> writer_;  // Never null.
  std::deque<Segment> segments_;           // The last is writer_'s.
  std::deque<Chunk> chunks_;               // The last is being filled.
  StoreBytes full_;                        // The tables of the full segments in the ring.
  std::uint64_t next_ = 0;

  std::atomic<std::uint64_t> stored_{0};
  std::atomic<std::uint64_t> discarded_{0};
  std::atomic<std::shared_ptr<const StoreView::Catalog>> catalog_;
};

}  // namespace qi::capture
