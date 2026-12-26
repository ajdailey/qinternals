#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "clock_ticks.h"
#include "qi/capture/event.h"
#include "qi/native/performance_clock.h"
#include "qi/native/sha256.h"

namespace qi::capture::detail {

// The numbers of docs/qic-format.md, for the writer and the reader.

inline constexpr std::string_view kQicMagic = "QICAP\r\n\x1A";
inline constexpr std::string_view kQicEndMagic = "QICEND\r\n";
inline constexpr std::uint32_t kQicVersion = 1;
inline constexpr std::size_t kKindsInVersion1 = 57;
static_assert(kEventKinds == kKindsInVersion1,
              "a new kind needs a new format version: a reader refuses it");

inline constexpr std::size_t kPreambleBytes = 16;  // Magic, version and header size.
inline constexpr std::size_t kHeaderBytes = 96;
inline constexpr std::size_t kIndexEntryBytes = 64;
inline constexpr std::size_t kTrailerBytes = 56;
inline constexpr std::size_t kMostSections = 65'536;
inline constexpr std::size_t kFewestSections = 3;                   // Header, counts and names.
inline constexpr std::size_t kSectionBytes = std::size_t{1} << 20;  // Uncompressed.

inline constexpr std::size_t kRowBytes = 68;
inline constexpr std::size_t kFrameNumberBytes = 4;
inline constexpr std::size_t kFrameBytes = 12;
inline constexpr std::size_t kModuleBytes = 20;
inline constexpr std::size_t kProcessBytes = 24;
inline constexpr std::size_t kLeastStringBytes = 4;

inline constexpr std::size_t kMostReasonUnits = 4096;
inline constexpr std::size_t kMostFolderUnits = 32'767;
inline constexpr std::size_t kMostDeviceUnits = 1024;
inline constexpr std::size_t kMostSidUnits = 256;
inline constexpr std::size_t kMostDrives = 64;

// In file order; those of a segment are kChunk to kStrings.
enum class SectionKind : std::uint8_t {
  kHeader = 1,
  kCounts,
  kChunk,
  kFrames,
  kModules,
  kProcesses,
  kStrings,
  kNames,
};
enum class SectionCoding : std::uint8_t { kStored = 0, kCompressed = 1 };

struct IndexEntry {
  SectionKind kind = SectionKind::kHeader;
  SectionCoding coding = SectionCoding::kStored;
  std::uint32_t segment = 0;
  std::uint32_t count = 0;
  std::uint64_t offset = 0;
  std::uint32_t stored = 0;  // Bytes in the file.
  std::uint32_t length = 0;  // Bytes uncompressed.
  native::Sha256Digest digest{};
};

inline constexpr std::int64_t kMostFrequency = 100'000'000'000;
inline constexpr std::int64_t kMostCounter = std::int64_t{1} << 62;
inline constexpr std::uint64_t kMostSystemTime = 2'300'000'000'000'000'000;
inline constexpr std::int32_t kMostOffsetMinutes = 1440;
inline constexpr std::int64_t kMostSeconds = 10'000'000'000;  // From the start to a row.
// A row's UTC time, FILETIME: a day after 1601 began, so that no offset puts its local time before.
inline constexpr std::int64_t kLeastRowTicks = std::int64_t{86'400} * kTicksPerSecond;
inline constexpr std::uint64_t kMostRowNumber = std::uint64_t{1} << 62;
inline constexpr std::uint64_t kMostLosses = std::uint64_t{1} << 60;
inline constexpr std::uint64_t kMostElapsed = 10'000'000'000'000;  // Milliseconds.

// The limits of the clock and of a row's times: within them, no time of the CSV overflows
// or is before 1601.
[[nodiscard]] constexpr bool ClockFits(const native::PerformanceClock& clock,
                                       std::int32_t offset_minutes) noexcept {
  return clock.frequency >= 1 && clock.frequency <= kMostFrequency && clock.counter >= 0 &&
         clock.counter <= kMostCounter && clock.system_time <= kMostSystemTime &&
         offset_minutes >= -kMostOffsetMinutes && offset_minutes <= kMostOffsetMinutes;
}
// `counts` within kMostSeconds of 0; `clock` fits.
[[nodiscard]] constexpr bool CountsFit(const native::PerformanceClock& clock,
                                       std::int64_t counts) noexcept {
  const std::int64_t seconds = counts / clock.frequency;
  return seconds > -kMostSeconds && seconds < kMostSeconds;
}
[[nodiscard]] constexpr bool TimesFit(const native::PerformanceClock& clock,
                                      const StoredEvent& row) noexcept {
  return row.time >= 0 && row.time <= kMostCounter && CountsFit(clock, row.time - clock.counter) &&
         static_cast<std::int64_t>(clock.system_time) +
                 TicksOf(row.time - clock.counter, clock.frequency) >=
             kLeastRowTicks &&
         row.duration >= kNoDuration && CountsFit(clock, row.duration);
}

}  // namespace qi::capture::detail
