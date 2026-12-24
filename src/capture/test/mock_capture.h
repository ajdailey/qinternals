// A store with every kind of row, for the capture file's tests.

#pragma once

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "mock_modules.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::capture::test {

inline constexpr std::int64_t kMockFrequency = 10'000'000;
inline constexpr std::int64_t kMockCounter = 5'000'000;
// 2026-12-22 10:00:00 UTC.
inline constexpr std::uint64_t kMockSystemTime = 134'424'072'000'000'000;
inline constexpr std::uint32_t kMockGap = 3;

[[nodiscard]] inline CaptureFacts MockFacts() {
  static const CaptureFacts kFacts{.writer = {1, 2, 3},
                                   .windows = {.major = 10, .minor = 0, .build = 26300},
                                   .architecture = CaptureArchitecture::kArm64,
                                   .clock = {.frequency = kMockFrequency,
                                             .counter = kMockCounter,
                                             .system_time = kMockSystemTime},
                                   .offset_minutes = -570,
                                   .filter = FilterOperations::kUnavailable,
                                   .buffer_kib = 64,
                                   .minimum_buffers = 5,
                                   .maximum_buffers = 6,
                                   .flush_seconds = 7,
                                   .losses = {.dropped = 11,
                                              .gaps = 12,
                                              .decode_failed = 13,
                                              .oversized = 14,
                                              .decoder_threw = 15,
                                              .events_lost = 16,
                                              .buffers_lost = 17},
                                   .elapsed_ms = 18'500,
                                   .complete = false,
                                   .ended = true,
                                   .reason = L"mock reason",
                                   .filter_reason = L"mock build"};
  return kFacts;
}

[[nodiscard]] inline CsvFormat FormatOf(const CaptureFacts& facts) {
  return {.clock = facts.clock, .offset_minutes = facts.offset_minutes, .stacks = facts.stacks};
}

// Appends rows of each EventKind in turn, with stacks, half stacks, gap markers, completions,
// rows without a name and texts outside ASCII; `from` numbers the first.
class MockRows {
 public:
  void Append(EventStore& store, std::uint32_t from, std::uint32_t count) {
    for (std::uint32_t i = from; i < from + count; ++i) {
      AppendOne(store, i);
    }
  }

 private:
  static constexpr std::uint32_t kProcesses = 7;
  static constexpr std::uint32_t kPaths = 50;
  static constexpr std::uint64_t kBase = 0x7FF0'0000'0000;
  static constexpr std::uint64_t kSize = 0x10'0000;

  void AppendOne(EventStore& store, std::uint32_t i) {
    const auto kind = static_cast<EventKind>(i % kEventKinds);
    const StoredEvent fields{.time = kMockCounter + (std::int64_t{i} * 1000),
                             .duration = i % 3 == 0 ? kNoDuration : std::int64_t{i} * 7,
                             .value = kind == EventKind::kDropped ? kMockGap : i,
                             .value2 = std::uint64_t{i} << 33U,
                             .tid = i % 11,
                             .status = i % 5 == 0 ? 0xC000'0034 : 0,
                             .size = i % 4096,
                             .info = i % 13,
                             .info2 = i % 17,
                             .kind = kind,
                             .flags = static_cast<std::uint8_t>(i % 256)};
    if (kind == EventKind::kDropped) {
      store.Append({.fields = fields});
      return;
    }
    const std::uint32_t number = i % kProcesses;
    const ProcessInfo process{
        .id = number + 1,
        .key = {.pid = 4000 + number, .create_time = number},
        .parent_pid = 4,
        .image = std::format(L"\\Device\\Mock1\\a{}, b.exe", number),
        .command_line = number == 0 ? L"" : std::format(L"mock \"{}\"", number)};
    const std::wstring path = i % 19 == 0
                                  ? std::wstring()
                                  : std::format(L"\\Device\\Mock{}\\folder {}\\\u4e2d{}.txt",
                                                1 + (i % 2), i % kPaths, i % kPaths);
    const std::wstring detail =
        i % 4 == 0 ? std::format(L"\\Device\\Mock2\\new {}", i % 29) : std::wstring();
    constexpr std::uint64_t kKernel = 0xFFFF'F800'0000'0000;
    constexpr std::uint64_t kUser = 0x7FF0'0000'1000;
    const std::array<std::uint64_t, 5> stack{kKernel, kKernel + (i % 31), kUser + (i % 41),
                                             kUser * 2, std::uint64_t{0x1000} + (i % 3)};
    const std::size_t frames = (fields.flags & event_flag::kHalfStack) != 0 ? 2 : i % 6;
    store.Append({.fields = fields,
                  .process = &process,
                  .path = path,
                  .detail = detail,
                  .stack = {.addresses = std::span(stack).first(frames), .modules = &modules_}});
  }

  ModuleInfo module_{
      .id = 1, .base = kBase, .size = kSize, .path = L"\\Device\\Mock1\\Windows\\m,1.dll"};
  OneModule modules_{module_};
};

inline constexpr std::size_t kRoomForAll = std::size_t{64} << 20;
// Chunks of 64 KiB and segments of two: a few thousand rows fill several. The least bytes hold
// about 12,000 rows.
[[nodiscard]] inline StoreLimits SmallSegments(std::size_t bytes = kRoomForAll) {
  constexpr std::size_t kChunk = std::size_t{64} << 10;
  return {.bytes = bytes, .chunk_bytes = kChunk, .segment_chunks = 2};
}

// The CSV of `rows`, through a file.
[[nodiscard]] inline std::string CsvOf(const StoreView& rows, const CsvFormat& format) {
  constexpr std::uint64_t kMostBytes = std::uint64_t{256} << 20;
  const test_support::ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"rows.csv").wstring();
  const Result<CsvFile> written = CsvExporter(format).Write(
      rows, path, {}, [](std::uint64_t /*written*/, std::uint64_t /*total*/) {});
  EXPECT_TRUE(written.has_value()) << written.error().ToString();
  const Result<std::vector<std::byte>> read = native::ReadFileCapped(path, kMostBytes);
  EXPECT_TRUE(read.has_value());
  std::string text;
  for (const std::byte byte : read.value_or(std::vector<std::byte>())) {
    text.push_back(static_cast<char>(byte));
  }
  return text;
}

}  // namespace qi::capture::test
