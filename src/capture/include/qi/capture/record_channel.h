#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/capture/byte_ring.h"
#include "qi/capture/losses.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/spsc_queue.h"
#include "qi/common/error.h"

namespace qi::capture {

// A channel's bounds. A record needs a queue slot and its parts' bytes; one whose parts pass
// `max_record_bytes` is never stored.
struct ChannelLimits {
  std::size_t records = 0;
  std::size_t bytes = 0;
  std::size_t max_record_bytes = 0;
};

// Provisional bounds, until the event rates are measured on Windows. A busy system gives 323,000
// records a second, about 230,000 of them the kernel session's. At the mean parts of a record
// ("Bounds" in src/capture/docs/bounds.md) each channel's records fill before its parts do:
// - Kernel: 1,048,576 records (128 MiB) hold 4.5 s, 32 MiB of parts 24 s at 6 bytes a record.
// - Manifest: 262,144 records (32 MiB) hold 2.6 s, 64 MiB of parts 4.0 s at 165 bytes a record.
// 128 KiB per record covers a 32,767-character path, a command line and a stack.
inline constexpr ChannelLimits kManifestChannelLimits{.records = std::size_t{1} << 18,
                                                      .bytes = std::size_t{64} << 20,
                                                      .max_record_bytes = std::size_t{128} << 10};
inline constexpr ChannelLimits kKernelChannelLimits{.records = std::size_t{1} << 20,
                                                    .bytes = std::size_t{32} << 20,
                                                    .max_record_bytes = std::size_t{128} << 10};

// The parts of one record, readable while the channel's TryPop visits it.
class PartReader {
 public:
  PartReader(const ByteRing& ring, const RawRecord& record) noexcept
      : ring_(&ring), record_(&record) {}

  [[nodiscard]] std::size_t Size(Part part) const noexcept {
    return record_->part_size.at(PartIndex(part));
  }
  // Copies the part into `out`, which holds Size(part) bytes.
  void CopyTo(Part part, std::span<std::byte> out) const;
  [[nodiscard]] std::vector<std::byte> Bytes(Part part) const;

 private:
  const ByteRing* ring_;
  const RawRecord* record_;
};

// One consumer's decoded records on their way to the merge: a SpscQueue of RawRecord beside a
// ByteRing of their parts. The consumer thread produces; one other thread consumes. A record with
// no room is never waited for: it is counted Dropped, and the next record stored carries the
// count of the run it ended (RawRecord::dropped_before), so each gap is marked once at its
// position. Counters are readable from any thread.
class RecordChannel {
 public:
  // Throws std::invalid_argument for a limit of 0.
  explicit RecordChannel(const ChannelLimits& limits);

  // Producer: stores the record and its parts, or counts it Dropped or oversized.
  void Push(const Draft& draft);
  // Producer: an event the decoder refused; the first error is kept for the WARN.
  void CountDecodeFailure(const Error& error) noexcept;
  // Producer, inside a catch handler: a decoder threw; the first exception's text is kept for the
  // WARN.
  void CountDecoderThrew() noexcept;

  // Consumer: visits the oldest record with its parts, then frees them; false when none is
  // queued. `visit(const RawRecord&, const PartReader&)` must not keep the reader.
  template <typename Visit>
  bool TryPop(Visit&& visit) {
    const std::optional<RawRecord> record = records_.TryPop();
    if (!record) {
      return false;
    }
    const ReleaseOnExit release(bytes_, End(*record));
    std::forward<Visit>(visit)(*record, PartReader(bytes_, *record));
    return true;
  }

  // Counts so far; the session counters stay 0 here.
  [[nodiscard]] LossCounts Losses() const noexcept;
  [[nodiscard]] LossTexts Texts() const;
  // Records dropped after the last record stored: a gap no record marks yet. Final once the
  // producer has ended: after CaptureSessions::Stop returns true. After a Stop that returns false
  // the trailing gap is unknown.
  [[nodiscard]] std::uint64_t TrailingGap() const noexcept {
    return pending_gap_.load(std::memory_order_acquire);
  }
  [[nodiscard]] const ChannelLimits& limits() const noexcept { return limits_; }
  // Both buffers, allocated whole at construction. A page takes physical memory once a record
  // reaches it.
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return (records_.capacity() * sizeof(RawRecord)) + bytes_.capacity();
  }
  // Records queued now, for a measurement: approximate beside a running producer or consumer.
  [[nodiscard]] std::size_t Queued() const noexcept { return records_.SizeApprox(); }

 private:
  // Frees a record's bytes when the visit returns or throws.
  class ReleaseOnExit {
   public:
    ReleaseOnExit(ByteRing& ring, std::uint64_t end) noexcept : ring_(&ring), end_(end) {}
    ReleaseOnExit(const ReleaseOnExit&) = delete;
    ReleaseOnExit& operator=(const ReleaseOnExit&) = delete;
    ReleaseOnExit(ReleaseOnExit&&) = delete;
    ReleaseOnExit& operator=(ReleaseOnExit&&) = delete;
    ~ReleaseOnExit() { ring_->Release(end_); }

   private:
    ByteRing* ring_;
    std::uint64_t end_;
  };

  // The position after a record's last part: its parts are written one after another.
  [[nodiscard]] static std::uint64_t End(const RawRecord& record) noexcept;
  void Drop() noexcept;

  ChannelLimits limits_;
  SpscQueue<RawRecord> records_;
  ByteRing bytes_;
  std::uint64_t next_sequence_ = 0;  // The producer's alone.
  std::atomic<std::uint64_t> pending_gap_{0};
  std::atomic<std::uint64_t> dropped_{0};
  std::atomic<std::uint64_t> gaps_{0};
  std::atomic<std::uint64_t> decode_failed_{0};
  std::atomic<std::uint64_t> oversized_{0};
  std::atomic<std::uint64_t> decoder_threw_{0};
  // Each text is written once by the producer before its flag is set, and read after it.
  std::optional<std::wstring> first_decode_failure_;
  std::atomic<bool> decode_failure_kept_{false};
  std::optional<std::wstring> first_throw_;
  std::atomic<bool> throw_kept_{false};
};

}  // namespace qi::capture
