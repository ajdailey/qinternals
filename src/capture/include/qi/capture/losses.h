#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::capture {

// What a capture lost, by reason. Each reason has its own counter.
struct LossCounts {
  std::uint64_t dropped = 0;        // Queue full: the channel had no room (Dropped).
  std::uint64_t gaps = 0;           // Runs of dropped records, each marked once.
  std::uint64_t decode_failed = 0;  // An event the decoder refused: no schema, a short payload.
  std::uint64_t oversized = 0;      // A record whose parts pass the channel's per-record limit.
  std::uint64_t decoder_threw = 0;  // A decoder threw on the consumer thread.
  std::uint64_t events_lost = 0;    // The sessions' EventsLost.
  std::uint64_t buffers_lost = 0;   // The sessions' RealTimeBuffersLost.

  LossCounts& operator+=(const LossCounts& other) noexcept;
  friend bool operator==(const LossCounts&, const LossCounts&) = default;
};

// Whether a record is missing without a gap marker in its channel: when is not known.
[[nodiscard]] constexpr bool LostWithoutMarker(const LossCounts& counts) noexcept {
  return (counts.decode_failed | counts.oversized | counts.decoder_threw | counts.events_lost |
          counts.buffers_lost) != 0;
}

// The first error text of each reason that keeps one, for its WARN.
struct LossTexts {
  std::optional<std::wstring> decode_failed{};
  std::optional<std::wstring> decoder_threw{};
};

// Logs one WARN per loss reason per capture, the first time its count is above 0, under
// component `capture`; never one per event. Not thread-safe: one reporter per capture.
class LossWarnings {
 public:
  void Report(const LossCounts& counts, const LossTexts& texts, LogSink& log);

 private:
  static constexpr std::size_t kKinds = 5;  // Dropped, decode, oversized, threw, session.
  std::array<bool, kKinds> warned_{};
};

}  // namespace qi::capture
