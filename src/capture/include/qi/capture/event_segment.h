#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "qi/capture/append_table.h"
#include "qi/capture/event.h"
#include "qi/capture/hash_index.h"
#include "qi/capture/string_pool.h"

namespace qi::capture {

// The strings, processes, modules and frames the rows of one run of chunks name. The run's chunks
// share it, and it is freed with the last of them, so nothing a kept row names is freed and
// nothing only released rows name stays. A string a later run also names is stored again there.
struct EventSegment {
  // Rows of a block, and blocks of a table.
  static constexpr std::size_t kProcessBlock = 1024;
  static constexpr std::size_t kModuleBlock = 4096;
  static constexpr std::size_t kFrameBlock = 16384;
  static constexpr std::size_t kBlocks = 64;
  // 1,048,576 frames end a segment: their index then never passes 48 MiB, and the appender stops
  // for no longer than it takes to fill one of that size.
  static constexpr std::size_t kFrameBlocks = 64;

  StringPool strings;
  AppendTable<ProcessRow, kProcessBlock, kBlocks> processes;
  AppendTable<ModuleRow, kModuleBlock, kBlocks> modules;
  AppendTable<FrameRow, kFrameBlock, kFrameBlocks> frames;
};

// What the store holds, in bytes, by structure.
struct StoreBytes {
  std::size_t chunks = 0;
  std::size_t strings = 0;
  std::size_t processes = 0;
  std::size_t modules = 0;
  std::size_t frames = 0;
  std::size_t indexes = 0;  // The appender's lookups of the segment being filled.

  [[nodiscard]] std::size_t Total() const noexcept {
    return chunks + strings + processes + modules + frames + indexes;
  }
};

// The appender's side of the segment being filled: adds each string, process, module and frame
// once. Dropped when the next segment starts.
class SegmentWriter {
 public:
  // `frames`: the frames to expect, whose index is allocated here and not grown to when it takes at
  // most `most_bytes`.
  SegmentWriter(std::size_t frames, std::size_t most_bytes)
      : segment_(std::make_shared<EventSegment>()), strings_(segment_->strings) {
    if (decltype(frames_)::BytesFor(frames) <= most_bytes) {
      frames_.Reserve(frames);
    }
  }

  // `draft` as a row of this segment, but for its frames.
  [[nodiscard]] StoredEvent Row(const EventDraft& draft);
  [[nodiscard]] std::uint32_t Frame(const DraftFrame& frame);

  [[nodiscard]] std::size_t frames() const noexcept { return segment_->frames.size(); }
  // Whether every table has room for one more row with `frames` frames.
  [[nodiscard]] bool HasRoom(std::size_t frames) const noexcept;
  [[nodiscard]] const std::shared_ptr<EventSegment>& segment() const noexcept { return segment_; }
  // The segment's tables and the indexes; no chunks.
  [[nodiscard]] StoreBytes RetainedBytes() const noexcept;

 private:
  struct FrameKey {
    std::uint64_t address = 0;
    std::uint32_t module = kNoModule;
    friend bool operator==(const FrameKey&, const FrameKey&) = default;
  };
  struct HashFrame {
    [[nodiscard]] std::uint64_t operator()(const FrameKey& key) const noexcept {
      constexpr unsigned kAboveUserAddresses = 48;
      return MixBits(key.address ^ (std::uint64_t{key.module} << kAboveUserAddresses));
    }
  };

  [[nodiscard]] std::uint32_t Process(const ProcessInfo& process);
  [[nodiscard]] std::uint32_t Module(const ModuleInfo& module);

  std::shared_ptr<EventSegment> segment_;
  StringInterner strings_;
  HashIndex<std::uint64_t> processes_;  // By instance and revision.
  HashIndex<std::uint64_t> modules_;    // By ModuleInfo::id.
  HashIndex<FrameKey, HashFrame> frames_;
};

}  // namespace qi::capture
