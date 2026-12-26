// EventStore: chunks, segments, the ring, its byte accounting, and readers beside the appender.

#include "qi/capture/event_store.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "mock_modules.h"
#include "qi/capture/event.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/stack_index.h"
#include "qi/capture/string_pool.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

constexpr std::size_t kSmallChunk = std::size_t{64} << 10;
constexpr std::uint32_t kFirstPid = 4000;
constexpr std::uint64_t kCreateTime = 7;
constexpr std::uint64_t kPaths = 1000;
constexpr std::uint64_t kOffsets = 100;
constexpr std::uint64_t kModuleBytes = 0x1000;

[[nodiscard]] ProcessInfo MockProcess(std::uint32_t id = 1) {
  return {.id = id,
          .revision = 0,
          .key = {.pid = kFirstPid + id, .create_time = kCreateTime},
          .parent_pid = 4,
          .image = L"mock.exe",
          .command_line = L"mock.exe --flagword"};
}

// Row `number`: its time, path and frames all derive from it, so a reader can check them.
void AppendNumbered(EventStore& store, std::uint64_t number, const ProcessInfo& process,
                    const ModuleInfo& module) {
  const std::wstring path = std::format(L"\\Device\\Mock\\{}", number % kPaths);
  const std::array<std::uint64_t, 2> stack{module.base + (number % kOffsets), number % kOffsets};
  const test::OneModule modules(module);
  store.Append({.fields = {.time = static_cast<std::int64_t>(number), .kind = EventKind::kFileRead},
                .process = &process,
                .path = path,
                .detail = {},
                .stack = {.addresses = std::span(stack).first(number % 3), .modules = &modules}});
}

[[nodiscard]] bool IsNumbered(const EventRow& row, std::uint64_t number) {
  const std::vector<FrameRow> frames = row.Frames();
  bool good = std::cmp_equal(row.event().time, number) &&
              row.Path() == std::format(L"\\Device\\Mock\\{}", number % kPaths) &&
              row.Process().pid == kFirstPid + 1 && row.Text(row.Process().image) == L"mock.exe" &&
              frames.size() == number % 3;
  if (good && !frames.empty()) {
    const std::optional<ModuleRow> module = row.Module(frames.front().module);
    good = module && row.Text(module->path) == L"mock.dll" &&
           frames.front().address == module->base + (number % kOffsets);
  }
  return good;
}

constexpr std::uint64_t kModuleBase = 0x10000;

[[nodiscard]] ModuleInfo MockModule() {
  return {.id = 1, .base = kModuleBase, .size = kModuleBytes, .path = L"mock.dll"};
}

TEST(EventStoreTest, ARowReadsBackWithItsNamesProcessAndStack) {
  constexpr std::uint64_t kRows = 100;
  EventStore store{StoreLimits{}};
  const ProcessInfo process = MockProcess();
  const ModuleInfo module = MockModule();
  for (std::uint64_t i = 0; i < kRows; ++i) {
    AppendNumbered(store, i, process, module);
  }
  const StoreView view = store.View();
  EXPECT_EQ(view.first(), 0U);
  ASSERT_EQ(view.end(), kRows);
  for (std::uint64_t i = 0; i < kRows; ++i) {
    ASSERT_TRUE(view.At(i).has_value());
    EXPECT_TRUE(IsNumbered(*view.At(i), i)) << i;
  }
  EXPECT_FALSE(view.At(kRows).has_value());
  AppendNumbered(store, kRows, process, module);
  EXPECT_EQ(view.end(), kRows) << "a view does not grow";
  EXPECT_EQ(store.View().end(), kRows + 1);
}

TEST(EventStoreTest, AProcessHasOneRowPerStateOfWhatIsKnown) {
  EventStore store{StoreLimits{}};
  ProcessInfo process = MockProcess();
  const ModuleInfo module = MockModule();
  AppendNumbered(store, 0, process, module);
  AppendNumbered(store, 1, process, module);
  process.revision = 1;
  process.command_line = L"longer";
  AppendNumbered(store, 2, process, module);
  const StoreView view = store.View();
  const std::optional<EventRow> first = view.At(0);
  const std::optional<EventRow> second = view.At(1);
  const std::optional<EventRow> changed = view.At(2);
  if (!first || !second || !changed) {
    GTEST_FAIL() << "three rows";
  }
  EXPECT_EQ(first->event().process, second->event().process);
  EXPECT_NE(second->event().process, changed->event().process);
  EXPECT_EQ(second->Text(second->Process().command_line), L"mock.exe --flagword");
  EXPECT_EQ(changed->Text(changed->Process().command_line), L"longer");
}

TEST(EventStoreTest, TheRingWrapsManyTimesWithinItsLimitAndAReaderKeepsAReleasedChunk) {
  EventStore store{
      {.bytes = StoreLimits::kMinimumBytes, .chunk_bytes = kSmallChunk, .segment_chunks = 4}};
  const ProcessInfo process = MockProcess();
  const ModuleInfo module = MockModule();
  constexpr std::uint64_t kHeld = 500;
  for (std::uint64_t i = 0; i < kHeld; ++i) {
    AppendNumbered(store, i, process, module);
  }
  const StoreView held = store.View();
  constexpr std::uint64_t kRows = 1'000'000;
  constexpr std::uint64_t kStride = 97;
  std::size_t most = 0;
  for (std::uint64_t i = kHeld; i < kRows; ++i) {
    AppendNumbered(store, i, process, module);
    most = std::max(most, store.RetainedBytes().Total());
  }
  EXPECT_LE(most, store.limits().bytes);
  const StoreView view = store.View();
  EXPECT_EQ(view.end(), kRows);
  EXPECT_GT(view.first(), kRows / 2);
  EXPECT_EQ(store.Discarded(), view.first());
  EXPECT_EQ(store.Stored(), kRows);
  EXPECT_FALSE(view.At(view.first() - 1).has_value());
  for (std::uint64_t i = view.first(); i < view.end(); i += kStride) {
    ASSERT_TRUE(IsNumbered(*view.At(i), i)) << i;
  }
  for (std::uint64_t i = 0; i < kHeld; ++i) {
    ASSERT_TRUE(IsNumbered(*held.At(i), i)) << "released row " << i;
  }
}

// Distinct strings only released rows name do not stay: the tables end with their chunks.
TEST(EventStoreTest, StringsOfReleasedRowsAreReclaimed) {
  constexpr std::size_t kLimit = std::size_t{16} << 20;
  constexpr std::uint64_t kRows = 400'000;
  EventStore store{{.bytes = kLimit, .chunk_bytes = kSmallChunk}};
  const ProcessInfo process = MockProcess();
  std::size_t text = 0;
  for (std::uint64_t i = 0; i < kRows; ++i) {
    const std::wstring path = std::format(L"\\Device\\Mock\\unique\\{:0>60}", i);
    text += path.size() * sizeof(wchar_t);
    store.Append({.fields = {.kind = EventKind::kFileRead}, .process = &process, .path = path});
  }
  EXPECT_GT(text, store.limits().bytes * 2);
  EXPECT_LE(store.RetainedBytes().Total(), store.limits().bytes);
  const StoreView view = store.View();
  const std::optional<EventRow> oldest = view.At(view.first());
  if (!oldest) {
    GTEST_FAIL() << "no row";
  }
  EXPECT_TRUE(oldest->Path().ends_with(std::format(L"{}", view.first())));
}

TEST(EventStoreTest, RetainedBytesIsTheSumOfItsBlocks) {
  constexpr std::size_t kLimit = std::size_t{256} << 20;
  EventStore store{StoreLimits{.bytes = kLimit}};
  const StoreBytes fresh = store.RetainedBytes();
  EXPECT_EQ(fresh.Total(), kEventChunkBytes) << "an empty store has one chunk";
  const ProcessInfo process = MockProcess();
  const ModuleInfo module = MockModule();
  // A chunk's rows, their frames as the numbering gives them, by the chunk's own arithmetic.
  std::size_t chunks = 1;
  std::size_t used = 0;
  constexpr std::uint64_t kRows = 100'000;
  for (std::uint64_t i = 0; i < kRows; ++i) {
    const std::size_t row = sizeof(StoredEvent) + ((i % 3) * sizeof(std::uint32_t));
    if (used + row > kEventChunkBytes) {
      ++chunks;
      used = 0;
    }
    used += row;
    AppendNumbered(store, i, process, module);
  }
  const StoreBytes bytes = store.RetainedBytes();
  EXPECT_EQ(bytes.chunks, chunks * kEventChunkBytes);
  EXPECT_EQ(bytes.strings, StringPool::kBlockBytes) << "1,002 short strings fit one block";
  EXPECT_EQ(bytes.processes, EventSegment::kProcessBlock * sizeof(ProcessRow));
  EXPECT_EQ(bytes.modules, EventSegment::kModuleBlock * sizeof(ModuleRow));
  EXPECT_EQ(bytes.frames, EventSegment::kFrameBlock * sizeof(FrameRow));
  // Strings: 1,003 of 2,048 slots of 8 bytes. Processes and modules: 64 slots of 16. Frames: 200
  // of 512 slots of 24. Stack parts: 200 of 1,024 slots of 8, their 900 words in one block.
  EXPECT_EQ(bytes.indexes, (2048U * 8) + (2 * 64U * 16) + (512U * 24) + (1024U * 8) +
                               (StackIndex::kBlockWords * 8));
  EXPECT_EQ(bytes.Total(), bytes.chunks + bytes.strings + bytes.processes + bytes.modules +
                               bytes.frames + bytes.indexes);
}

TEST(EventStoreTest, ASegmentsChunksShareItsTablesAndEveryOnesAreCounted) {
  constexpr std::size_t kLimit = std::size_t{64} << 20;
  constexpr std::size_t kChunks = 5;
  EventStore store{{.bytes = kLimit, .chunk_bytes = kSmallChunk, .segment_chunks = 2}};
  const ProcessInfo process = MockProcess();
  const ModuleInfo module = MockModule();
  for (std::uint64_t i = 0; store.RetainedBytes().chunks < kChunks * kSmallChunk; ++i) {
    AppendNumbered(store, i, process, module);
  }
  constexpr std::size_t kSegments = 3;
  const StoreBytes bytes = store.RetainedBytes();
  EXPECT_EQ(bytes.processes, kSegments * EventSegment::kProcessBlock * sizeof(ProcessRow));
  EXPECT_EQ(bytes.modules, kSegments * EventSegment::kModuleBlock * sizeof(ModuleRow));
  EXPECT_EQ(bytes.strings, kSegments * StringPool::kBlockBytes);
}

// Row `number`, whose one frame no other row has.
void AppendNewFrame(EventStore& store, std::uint64_t number) {
  const ProcessInfo process = MockProcess();
  constexpr std::uint64_t kEveryRow = 0x1'0000'0000;
  ModuleInfo module = MockModule();
  module.size = kEveryRow;
  const std::array<std::uint64_t, 1> address{kModuleBase + number};
  const test::OneModule modules(module);
  store.Append({.fields = {},
                .process = &process,
                .path = {},
                .detail = {},
                .stack = {.addresses = address, .modules = &modules}});
}

TEST(EventStoreTest, ASegmentEndsAtItsFramesAndTheNextStartsWithAnIndexForAsMany) {
  constexpr std::uint64_t kMost =
      std::uint64_t{EventSegment::kFrameBlock} * EventSegment::kFrameBlocks;
  constexpr std::size_t kSlot = 24;
  EXPECT_LE(kMost, std::uint64_t{1} << 20U);
  constexpr std::size_t kNoOtherLimit = std::size_t{1} << 31U;
  EventStore store{{.bytes = kNoOtherLimit, .segment_chunks = kNoOtherLimit}};
  for (std::uint64_t i = 0; i < kMost; ++i) {
    AppendNewFrame(store, i);
  }
  const std::size_t one = store.RetainedBytes().modules;
  AppendNewFrame(store, kMost);
  EXPECT_EQ(store.RetainedBytes().modules, 2 * one) << "a second segment";
  EXPECT_GT(store.RetainedBytes().indexes, kMost * kSlot) << "room for the last one's frames";
}

// The index a segment starts with must not be what ends it.
TEST(EventStoreTest, AStoreAtItsLeastLimitFillsItsSegments) {
  constexpr std::uint64_t kRows = 200'000;
  EventStore store{{.bytes = StoreLimits::kMinimumBytes, .chunk_bytes = kSmallChunk}};
  std::size_t segments = 1;
  std::size_t indexes = 0;
  for (std::uint64_t i = 0; i < kRows; ++i) {
    AppendNewFrame(store, i);
    const std::size_t now = store.RetainedBytes().indexes;
    segments += now < indexes ? 1 : 0;  // They shrink where a segment starts.
    indexes = now;
  }
  constexpr std::size_t kLeast = 3;
  constexpr std::size_t kMostSegments = 40;
  EXPECT_GT(segments, kLeast);
  EXPECT_LT(segments, kMostSegments);
}

// Under a small limit an index as large as the last segment's would take the room of rows.
TEST(EventStoreTest, ASmallStoreKeepsNoIndexAheadOfItsFrames) {
  constexpr std::size_t kLimit = std::size_t{8} << 20;
  constexpr std::size_t kRowFrames = 35;
  constexpr std::uint64_t kRows = 20'000;
  EventStore store{{.bytes = kLimit}};
  const ProcessInfo process;
  const ModuleInfo module;
  const test::OneModule modules(module);
  constexpr std::uint64_t kFull = 10'000;  // The limit is reached by then.
  std::uint64_t least = kRows;
  std::uint64_t address = kModuleBase;
  for (std::uint64_t i = 0; i < kRows; ++i) {
    std::array<std::uint64_t, kRowFrames> stack{};
    std::ranges::generate(stack, [&address] { return address++; });
    store.Append({.fields = {.kind = EventKind::kFileRead},
                  .process = &process,
                  .path = {},
                  .detail = {},
                  .stack = {.addresses = stack, .modules = &modules}});
    if (i >= kFull) {
      least = std::min(least, store.Stored() - store.Discarded());
    }
  }
  constexpr std::uint64_t kLeastKept = 2000;  // 2,197 rows; 1,642 with the index reserved.
  EXPECT_GT(least, kLeastKept);
}

TEST(EventStoreTest, MarkersAreNeitherStoredEventsNorDiscarded) {
  EventStore store{{.bytes = StoreLimits::kMinimumBytes, .chunk_bytes = kSmallChunk}};
  const ProcessInfo process = MockProcess();
  std::uint64_t events = 0;
  constexpr std::uint64_t kRows = 400'000;
  constexpr std::uint64_t kMarkerEvery = 5;
  for (std::uint64_t i = 0; i < kRows; ++i) {
    if (i % kMarkerEvery == 0) {
      store.Append({.fields = {.value = 1, .kind = EventKind::kDropped}});
    } else {
      store.Append({.fields = {.kind = EventKind::kFileRead}, .process = &process});
      ++events;
    }
  }
  const StoreView view = store.View();
  std::uint64_t kept = 0;
  for (std::uint64_t i = view.first(); i < view.end(); ++i) {
    const std::optional<EventRow> row = view.At(i);
    if (!row) {
      GTEST_FAIL() << i;
    }
    kept += row->event().kind == EventKind::kFileRead ? 1U : 0U;
    EXPECT_EQ(row->Process().pid == 0, row->event().kind == EventKind::kDropped);
  }
  EXPECT_EQ(store.Stored(), events);
  EXPECT_GT(store.Discarded(), 0U);
  EXPECT_EQ(store.Discarded(), events - kept);
}

// Readers check every row they see while the appender fills and releases chunks.
TEST(EventStoreTest, ReadersSeeWholeRowsWhileTheAppenderRuns) {
  EventStore store{
      {.bytes = StoreLimits::kMinimumBytes, .chunk_bytes = kSmallChunk, .segment_chunks = 2}};
  constexpr std::uint64_t kRows = 300'000;
  constexpr std::uint64_t kChecks = 1000;
  constexpr std::uint64_t kStride = 31;
  constexpr std::uint64_t kNewest = 1000;
  std::atomic<bool> done{false};
  std::atomic<std::uint64_t> wrong{0};
  std::atomic<std::uint64_t> checked{0};
  const auto check = [&wrong, &checked](const StoreView& view, std::uint64_t number) {
    const std::optional<EventRow> row = view.At(number);
    wrong += row && IsNumbered(*row, number) ? 0U : 1U;
    ++checked;
  };
  {
    test_support::RecordingLogSink log;
    workers::Workers workers({}, log);
    for (int reader = 0; reader < 2; ++reader) {
      static_cast<void>(workers.Dedicated(L"store-reader", [&](const std::stop_token& /*stop*/) {
        while (!done.load()) {
          const StoreView view = store.View();
          for (std::uint64_t i = view.first(); i < view.end(); i += kStride) {
            check(view, i);
          }
          for (std::uint64_t i = 0; i < kNewest; ++i) {
            const StoreView newest = store.View();
            if (newest.end() != 0) {
              check(newest, newest.end() - 1);
            }
          }
        }
      }));
    }
    const ProcessInfo process = MockProcess();
    const ModuleInfo module = MockModule();
    for (std::uint64_t i = 0; i < kRows || checked.load() < kChecks; ++i) {
      AppendNumbered(store, i, process, module);
    }
    done.store(true);
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(wrong.load(), 0U);
}

TEST(EventStoreTest, TheDefaultLimitIsAShareOfTheMemoryUpToACap) {
  EXPECT_EQ(DefaultStoreLimits(std::uint64_t{4} << 30U).bytes, std::size_t{512} << 20U);
  EXPECT_EQ(DefaultStoreLimits(std::uint64_t{64} << 30U).bytes, std::size_t{1} << 30U);
}

TEST(StringPoolTest, AnInternedTextHasOneIdAndTheEmptyOneIsZero) {
  const auto pool = std::make_unique<StringPool>();
  StringInterner strings(*pool);
  EXPECT_EQ(strings.Intern(L""), 0U);
  const StringId a = strings.Intern(L"a");
  EXPECT_NE(a, 0U);
  EXPECT_EQ(strings.Intern(L"a"), a);
  EXPECT_NE(strings.Intern(L"b"), a);
  EXPECT_EQ(pool->Text(a), L"a");
  EXPECT_EQ(pool->Text(0), L"");
}

TEST(StringPoolTest, AStringThatDoesNotFitABlockGoesToTheNextWhole) {
  const auto pool = std::make_unique<StringPool>();
  const std::wstring longest(StringPool::kMaxChars, L'x');
  constexpr std::size_t kStrings = 5;
  std::vector<StringId> ids;
  ids.reserve(kStrings);
  for (std::size_t i = 0; i < kStrings; ++i) {
    ids.push_back(pool->Add(longest));
  }
  // Two fit a block, but for the first one, where id 0 has a place.
  EXPECT_EQ(pool->RetainedBytes(), 3 * StringPool::kBlockBytes);
  for (const StringId id : ids) {
    EXPECT_EQ(pool->Text(id), longest);
  }
  EXPECT_EQ(pool->Text(pool->Add(longest + L"y")), longest) << "a longer one is cut";
}

}  // namespace
}  // namespace qi::capture
