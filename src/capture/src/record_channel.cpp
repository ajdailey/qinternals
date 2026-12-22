#include "qi/capture/record_channel.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "qi/capture/losses.h"
#include "qi/capture/raw_record.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"

namespace qi::capture {
namespace {

[[nodiscard]] ChannelLimits Checked(const ChannelLimits& limits) {
  if (limits.records == 0 || limits.bytes == 0 || limits.max_record_bytes == 0) {
    throw std::invalid_argument("RecordChannel limit 0");
  }
  return limits;
}

}  // namespace

void PartReader::CopyTo(Part part, std::span<std::byte> out) const {
  const std::size_t index = PartIndex(part);
  ring_->Read(record_->part_offset.at(index), out.first(record_->part_size.at(index)));
}

std::vector<std::byte> PartReader::Bytes(Part part) const {
  std::vector<std::byte> bytes(Size(part));
  CopyTo(part, bytes);
  return bytes;
}

RecordChannel::RecordChannel(const ChannelLimits& limits)
    : limits_(Checked(limits)), records_(limits.records), bytes_(limits.bytes) {}

std::uint64_t RecordChannel::End(const RawRecord& record) noexcept {
  std::uint64_t end = record.part_offset.front();
  for (const std::uint32_t size : record.part_size) {
    end += size;
  }
  return end;
}

void RecordChannel::Drop() noexcept {
  dropped_.fetch_add(1, std::memory_order_relaxed);
  if (pending_gap_.load(std::memory_order_relaxed) == 0) {
    gaps_.fetch_add(1, std::memory_order_relaxed);
  }
  pending_gap_.fetch_add(1, std::memory_order_release);
}

void RecordChannel::Push(const Draft& draft) {
  std::size_t total = 0;
  for (const std::span<const std::byte> part : draft.parts) {
    if (part.size() > limits_.max_record_bytes - total) {
      oversized_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    total += part.size();
  }
  if (total > bytes_.capacity()) {
    oversized_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (bytes_.Free() < total) {
    Drop();
    return;
  }
  RawRecord record = draft.record;
  record.sequence = next_sequence_;
  std::uint64_t position = bytes_.write_position();
  for (std::size_t i = 0; i < kPartCount; ++i) {
    const std::span<const std::byte> part = draft.parts.at(i);
    record.part_offset.at(i) = position;
    record.part_size.at(i) = static_cast<std::uint32_t>(part.size());
    bytes_.Write(position, part);
    position += part.size();
  }
  const std::uint64_t pending = pending_gap_.load(std::memory_order_relaxed);
  record.dropped_before = static_cast<std::uint32_t>(
      std::min<std::uint64_t>(pending, std::numeric_limits<std::uint32_t>::max()));
  if (!records_.TryPush(record)) {
    Drop();
    return;
  }
  bytes_.Commit(position);
  ++next_sequence_;
  pending_gap_.store(0, std::memory_order_release);
}

void RecordChannel::CountDecodeFailure(const Error& error) noexcept {
  decode_failed_.fetch_add(1, std::memory_order_relaxed);
  if (decode_failure_kept_.load(std::memory_order_relaxed)) {
    return;
  }
  try {
    first_decode_failure_ = error.ToString();
    decode_failure_kept_.store(true, std::memory_order_release);
  } catch (...) {
    first_decode_failure_.reset();  // Out of memory: the count stands without its text.
  }
}

void RecordChannel::CountDecoderThrew() noexcept {
  decoder_threw_.fetch_add(1, std::memory_order_relaxed);
  if (throw_kept_.load(std::memory_order_relaxed)) {
    return;
  }
  try {
    first_throw_ = CurrentExceptionText();
    throw_kept_.store(true, std::memory_order_release);
  } catch (...) {
    first_throw_.reset();
  }
}

LossCounts RecordChannel::Losses() const noexcept {
  return LossCounts{.dropped = dropped_.load(std::memory_order_relaxed),
                    .gaps = gaps_.load(std::memory_order_relaxed),
                    .decode_failed = decode_failed_.load(std::memory_order_relaxed),
                    .oversized = oversized_.load(std::memory_order_relaxed),
                    .decoder_threw = decoder_threw_.load(std::memory_order_relaxed),
                    .events_lost = 0,
                    .buffers_lost = 0};
}

LossTexts RecordChannel::Texts() const {
  LossTexts texts;
  if (decode_failure_kept_.load(std::memory_order_acquire)) {
    texts.decode_failed = first_decode_failure_;
  }
  if (throw_kept_.load(std::memory_order_acquire)) {
    texts.decoder_threw = first_throw_;
  }
  return texts;
}

}  // namespace qi::capture
