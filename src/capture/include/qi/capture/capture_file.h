#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/losses.h"
#include "qi/native/performance_clock.h"
#include "qi/native/windows_build.h"

namespace qi::capture {

// The values are those of the file (docs/qic-format.md).
enum class CaptureArchitecture : std::uint8_t { kOther = 0, kX64 = 1, kArm64 = 2 };
enum class FilterOperations : std::uint8_t { kOff = 0, kOn = 1, kUnavailable = 2 };

// What a capture file tells of its capture beside the rows.
struct CaptureFacts {
  static constexpr std::size_t kVersionParts = 3;
  std::array<std::uint32_t, kVersionParts> writer{};  // The version of QInternals that saved it.
  native::WindowsBuild windows{};                     // Of the PC that captured,
  CaptureArchitecture architecture = CaptureArchitecture::kOther;  // as is this.
  native::PerformanceClock clock{};                                // CaptureView::clock.
  std::int32_t offset_minutes = 0;                                 // CsvFormat::offset_minutes.
  // CaptureOptions.
  bool stacks = true;
  FilterOperations filter = FilterOperations::kOff;
  std::uint32_t buffer_kib = 0;
  std::uint32_t minimum_buffers = 0;
  std::uint32_t maximum_buffers = 0;
  std::uint32_t flush_seconds = 0;
  // CaptureView.
  LossCounts losses{};
  std::uint64_t elapsed_ms = 0;
  bool complete = true;
  bool ended = false;
  std::wstring reason{};
  std::wstring filter_reason{};  // Of FilterOperations::kUnavailable.
};

struct DriveName {
  wchar_t letter = L'\0';  // 'A' to 'Z'.
  std::wstring device{};   // "\Device\HarddiskVolume3".

  friend bool operator==(const DriveName&, const DriveName&) = default;
};

// What the display form of an NT path takes from the PC.
struct PathNames {
  std::vector<DriveName> drives{};
  std::wstring windows_directory{};  // Of \SystemRoot.
  std::wstring user_sid{};           // Of HKCU.

  friend bool operator==(const PathNames&, const PathNames&) = default;
};

// A capture file in memory.
struct LoadedCapture {
  CaptureFacts facts{};
  PathNames names{};
  StoreView rows{};
  std::uint64_t events = 0;  // As EventStore::Stored: with those discarded, without gap markers.
  StoreBytes retained{};
};

}  // namespace qi::capture
