// QicWriter read back by QicReader: every field of the rows, the CSV byte for byte, a store that
// has released rows, content larger than a section, and the saves that leave no file.

#include "qi/capture/qic_writer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mock_capture.h"
#include "mock_modules.h"
#include "path_name_use.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event.h"
#include "qi/capture/event_chunk.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_reader.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qic_format.h"
#include "qic_parts.h"

namespace qi::capture {
namespace {

using test_support::ScopedTempDir;

constexpr std::uint32_t kErrorInvalidData = 13;
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint64_t kMostBytes = std::uint64_t{256} << 20;
constexpr std::uint32_t kSeveralSegments = 20'000;

void NoProgress(std::uint64_t /*written*/, std::uint64_t /*total*/) {}

[[nodiscard]] std::size_t FilesIn(const ScopedTempDir& folder) {
  return static_cast<std::size_t>(
      std::distance(std::filesystem::directory_iterator(folder.path()), {}));
}

// A store's rows saved to a file and loaded from it.
class QicWriterTest : public ::testing::Test {
 public:
  [[nodiscard]] std::wstring Path() const { return (folder_.path() / L"mock.qic").wstring(); }

  [[nodiscard]] LoadedCapture SaveAndLoad(const StoreView& rows,
                                          const PathNameSource& names = {}) const {
    const Result<QicFile> saved =
        QicWriter(test::MockFacts(), names).Write(rows, Path(), {}, &NoProgress);
    EXPECT_TRUE(saved.has_value()) << saved.error().ToString();
    if (saved) {
      EXPECT_EQ(saved->rows, rows.end() - rows.first());
      EXPECT_EQ(saved->path, Path());
    }
    Result<LoadedCapture> loaded = QicReader().Load(Path(), {});
    EXPECT_TRUE(loaded.has_value()) << loaded.error().ToString();
    return loaded ? *std::move(loaded) : LoadedCapture{};
  }

  ScopedTempDir folder_;
  test::MockRows mock_;
};

void ExpectSameRow(const EventRow& row, const EventRow& want) {
  StoredEvent event = row.event();
  StoredEvent wanted = want.event();
  EXPECT_EQ(row.Path(), want.Path());
  EXPECT_EQ(row.Detail(), want.Detail());
  const ProcessRow process = row.Process();
  const ProcessRow wanted_process = want.Process();
  EXPECT_EQ(process.create_time, wanted_process.create_time);
  EXPECT_EQ(process.pid, wanted_process.pid);
  EXPECT_EQ(process.parent_pid, wanted_process.parent_pid);
  EXPECT_EQ(row.Text(process.image), want.Text(wanted_process.image));
  EXPECT_EQ(row.Text(process.command_line), want.Text(wanted_process.command_line));
  const std::vector<FrameRow> frames = row.Frames();
  const std::vector<FrameRow> wanted_frames = want.Frames();
  ASSERT_EQ(frames.size(), wanted_frames.size());
  for (std::size_t i = 0; i < frames.size(); ++i) {
    EXPECT_EQ(frames.at(i).address, wanted_frames.at(i).address);
    const std::optional<ModuleRow> module = row.Module(frames.at(i).module);
    const std::optional<ModuleRow> wanted_module = want.Module(wanted_frames.at(i).module);
    ASSERT_EQ(module.has_value(), wanted_module.has_value());
    if (module && wanted_module) {
      EXPECT_EQ(module->base, wanted_module->base);
      EXPECT_EQ(module->size, wanted_module->size);
      EXPECT_EQ(row.Text(module->path), want.Text(wanted_module->path));
    }
  }
  // The numbers of tables differ; the rest is one value.
  for (StoredEvent* each : {&event, &wanted}) {
    each->path = each->detail = each->process = each->frame_offset = 0;
  }
  const auto fields = [](const StoredEvent& of) {
    return std::array<std::uint64_t, 12>{static_cast<std::uint64_t>(of.time),
                                         static_cast<std::uint64_t>(of.duration),
                                         of.value,
                                         of.value2,
                                         of.tid,
                                         of.status,
                                         of.size,
                                         of.info,
                                         of.info2,
                                         of.frames,
                                         static_cast<std::uint64_t>(of.kind),
                                         of.flags};
  };
  EXPECT_EQ(fields(event), fields(wanted));
}

TEST_F(QicWriterTest, EveryRowComesBackAsItWasAndAsTheSameCsv) {
  EventStore store(test::SmallSegments());
  mock_.Append(store, 0, kSeveralSegments);
  const StoreView rows = store.View();
  const LoadedCapture loaded = SaveAndLoad(rows);
  ASSERT_EQ(loaded.rows.first(), rows.first());
  ASSERT_EQ(loaded.rows.end(), rows.end());
  std::set<const EventSegment*> segments;
  for (std::uint64_t number = rows.first(); number < rows.end() && !HasFailure(); ++number) {
    const std::optional<EventRow> row = loaded.rows.At(number);
    const std::optional<EventRow> want = rows.At(number);
    ASSERT_EQ(row.has_value(), want.has_value());
    if (row && want) {
      ExpectSameRow(*row, *want);
      segments.insert(&row->segment());
    }
  }
  EXPECT_GT(segments.size(), 3U);
  EXPECT_EQ(loaded.events, store.Stored());
  EXPECT_EQ(loaded.rows.discarded(), 0U);
  const CsvFormat format = test::FormatOf(test::MockFacts());
  EXPECT_TRUE(test::CsvOf(loaded.rows, test::FormatOf(loaded.facts)) == test::CsvOf(rows, format));
}

TEST_F(QicWriterTest, TheFactsOfTheCaptureComeBack) {
  const LoadedCapture loaded = SaveAndLoad(StoreView());
  EXPECT_EQ(loaded.rows.first(), loaded.rows.end());
  EXPECT_EQ(loaded.events, 0U);
  const CaptureFacts want = test::MockFacts();
  const CaptureFacts& facts = loaded.facts;
  EXPECT_EQ(facts.writer, want.writer);
  EXPECT_EQ(facts.windows.major, want.windows.major);
  EXPECT_EQ(facts.windows.minor, want.windows.minor);
  EXPECT_EQ(facts.windows.build, want.windows.build);
  EXPECT_EQ(facts.architecture, want.architecture);
  EXPECT_EQ(facts.clock.frequency, want.clock.frequency);
  EXPECT_EQ(facts.clock.counter, want.clock.counter);
  EXPECT_EQ(facts.clock.system_time, want.clock.system_time);
  EXPECT_EQ(facts.offset_minutes, want.offset_minutes);
  EXPECT_EQ(facts.stacks, want.stacks);
  EXPECT_EQ(facts.filter, want.filter);
  EXPECT_EQ(facts.buffer_kib, want.buffer_kib);
  EXPECT_EQ(facts.minimum_buffers, want.minimum_buffers);
  EXPECT_EQ(facts.maximum_buffers, want.maximum_buffers);
  EXPECT_EQ(facts.flush_seconds, want.flush_seconds);
  EXPECT_EQ(facts.losses, want.losses);
  EXPECT_EQ(facts.elapsed_ms, want.elapsed_ms);
  EXPECT_EQ(facts.complete, want.complete);
  EXPECT_EQ(facts.ended, want.ended);
  EXPECT_EQ(facts.reason, want.reason);
  EXPECT_EQ(facts.filter_reason, want.filter_reason);
}

// The ring has released rows, and releases all of the view's while the file is written.
TEST_F(QicWriterTest, AViewOfAFullStoreIsSavedWithWhatItMisses) {
  constexpr std::uint32_t kPastTheRing = 40'000;
  EventStore store(test::SmallSegments(StoreLimits::kMinimumBytes));
  mock_.Append(store, 0, kPastTheRing);
  const StoreView rows = store.View();
  ASSERT_GT(rows.first(), 0U);
  const std::uint64_t stored = store.Stored();
  ASSERT_EQ(rows.discarded(), store.Discarded());
  const std::string direct = test::CsvOf(rows, test::FormatOf(test::MockFacts()));
  bool filled = false;
  const Result<QicFile> saved =
      QicWriter(test::MockFacts()).Write(rows, Path(), {}, [&](std::uint64_t, std::uint64_t) {
        if (!std::exchange(filled, true)) {
          mock_.Append(store, 0, kPastTheRing);
        }
      });
  ASSERT_TRUE(saved.has_value()) << saved.error().ToString();
  EXPECT_GT(store.View().first(), rows.end());
  const Result<LoadedCapture> loaded = QicReader().Load(Path(), {});
  ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
  EXPECT_EQ(loaded->rows.first(), rows.first());
  EXPECT_EQ(loaded->rows.end(), rows.end());
  EXPECT_EQ(loaded->rows.discarded(), rows.discarded());
  EXPECT_EQ(loaded->events, stored);
  EXPECT_TRUE(test::CsvOf(loaded->rows, test::FormatOf(loaded->facts)) == direct);
  // Tables without what released rows named, and no chunk with unused room.
  EXPECT_GT(loaded->retained.chunks, 0U);
  // A store does not count its segment objects.
  EXPECT_LE(loaded->retained.Total() - loaded->retained.segments, store.RetainedBytes().Total());
}

// Chunks, frames and strings of more than one section each, and the longest text.
TEST_F(QicWriterTest, ContentLargerThanASectionIsSplit) {
  constexpr std::uint32_t kRows = 40'000;
  constexpr std::uint32_t kLongTexts = 20;
  constexpr std::size_t kTooLong = 70'000;
  const ProcessInfo process{.id = 1, .key = {.pid = 4, .create_time = 1}};
  const ModuleInfo module{.id = 1, .base = 0x1000, .size = 0x1000, .path = L"m.dll"};
  const test::OneModule modules(module);
  constexpr StoreLimits kRoom{.bytes = std::size_t{128} << 20};
  constexpr std::uint64_t kStacks = 0x10'0000;
  EventStore store(kRoom);
  std::vector<std::uint64_t> stack(3);
  for (std::uint32_t i = 0; i < kRows; ++i) {
    std::ranges::generate(stack,
                          [next = kStacks + (std::uint64_t{i} * 3)]() mutable { return next++; });
    const std::wstring text =
        i < kLongTexts ? std::wstring(kTooLong, static_cast<wchar_t>(L'a' + i)) : L"\\mock";
    store.Append({.fields = {.time = test::kMockCounter + i, .kind = EventKind::kFileRead},
                  .process = &process,
                  .path = text,
                  .stack = {.addresses = stack, .modules = &modules}});
  }
  const StoreView rows = store.View();
  const LoadedCapture loaded = SaveAndLoad(rows);
  ASSERT_EQ(loaded.rows.end(), kRows);
  const std::optional<EventRow> longest = loaded.rows.At(0);
  EXPECT_EQ(longest ? longest->Path().size() : 0, StringPool::kMaxChars);
  const CsvFormat format = test::FormatOf(test::MockFacts());
  EXPECT_TRUE(test::CsvOf(loaded.rows, format) == test::CsvOf(rows, format));

  const Result<std::vector<std::byte>> file = native::ReadFileCapped(Path(), kMostBytes);
  ASSERT_TRUE(file.has_value());
  test::QicParts parts(*file);
  for (const detail::SectionKind kind :
       {detail::SectionKind::kChunk, detail::SectionKind::kFrames, detail::SectionKind::kStrings}) {
    EXPECT_GT(
        std::ranges::count_if(
            parts.all(), [kind](const test::QicPart& part) { return part.entry.kind == kind; }),
        1);
  }
}

// As a store's view just after the release of every row before its new chunk.
TEST_F(QicWriterTest, ACaptureWithoutRowsKeepsItsPlace) {
  constexpr std::uint64_t kNext = 100;
  constexpr std::uint64_t kReleased = 98;
  const StoreView rows(std::make_shared<const StoreView::Catalog>(
      StoreView::Catalog{.chunks = {{.first = kNext,
                                     .chunk = std::make_shared<EventChunk>(kEventChunkBytes),
                                     .segment = std::make_shared<EventSegment>()}},
                         .discarded = kReleased}));
  const LoadedCapture loaded = SaveAndLoad(rows);
  EXPECT_EQ(loaded.rows.first(), kNext);
  EXPECT_EQ(loaded.rows.end(), kNext);
  EXPECT_FALSE(loaded.rows.At(kNext).has_value());
  EXPECT_EQ(loaded.rows.discarded(), kReleased);
  EXPECT_EQ(loaded.events, kReleased);
}

// Both reasons go to a console: a file must not control it or write lines of its own there.
TEST_F(QicWriterTest, AReasonIsReadWithoutControlCharacters) {
  CaptureFacts facts = test::MockFacts();
  facts.reason = L"a\x1b[2J\r\nqi: b\x7f\x9b";
  facts.filter_reason = L"c\t\x0085";
  ASSERT_TRUE(QicWriter(facts).Write(StoreView(), Path(), {}, &NoProgress).has_value());
  const Result<LoadedCapture> loaded = QicReader().Load(Path(), {});
  ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
  EXPECT_EQ(loaded->facts.reason, L"a [2J  qi: b  ");
  EXPECT_EQ(loaded->facts.filter_reason, L"c  ");
}

// The names a PC gives paths: only those the strings use, and a drive that came later.
TEST_F(QicWriterTest, TheFileHasTheNamesItsPathsUseAndNoOthers) {
  const ProcessInfo process{
      .id = 1, .image = L"\\Device\\Mock1\\a.exe", .command_line = L"\\systemroot\\mock -x"};
  EventStore store{StoreLimits{}};
  for (const wchar_t* path :
       {L"\\Device\\Mock10\\a", L"\\Device\\Mock3\\inner\\b", L"\\Device\\Late\\c",
        L"\\REGISTRY\\USER\\s-1-mock_Classes\\d", L"\\Device\\None\\e"}) {
    store.Append({.fields = {.time = test::kMockCounter, .kind = EventKind::kFileRead},
                  .process = &process,
                  .path = path});
  }
  PathNames names{.drives = {{.letter = L'C', .device = L"\\Device\\Mock1"},
                             {.letter = L'D', .device = L"\\Device\\Mock10"},
                             {.letter = L'E', .device = L"\\Device\\Mock2"},
                             {.letter = L'F', .device = L"\\Device\\Mock3"},
                             {.letter = L'G', .device = L"\\Device\\Mock3\\inner"},
                             {.letter = L'H', .device = L"\\Device\\Mock3\\INNER"}},
                  .windows_directory = L"C:\\Mock",
                  .user_sid = L"S-1-mock"};
  std::vector<std::wstring> missed;
  const LoadedCapture loaded = SaveAndLoad(store.View(), [&](std::wstring_view path) {
    if (!path.empty()) {
      missed.emplace_back(path);
    }
    if (path.starts_with(L"\\Device\\Late")) {
      names.drives.push_back({.letter = L'Z', .device = L"\\Device\\Late"});
    }
    return names;
  });
  EXPECT_EQ(missed, (std::vector<std::wstring>{L"\\Device\\Late\\c", L"\\Device\\None\\e"}));
  std::wstring letters;
  for (const DriveName& drive : loaded.names.drives) {
    letters.push_back(drive.letter);
  }
  std::ranges::sort(letters);
  EXPECT_EQ(letters, L"CDGZ");
  EXPECT_EQ(loaded.names.windows_directory, L"C:\\Mock");
  EXPECT_EQ(loaded.names.user_sid, L"S-1-mock");

  detail::PathNameUse none([&names](std::wstring_view) { return names; });
  for (const wchar_t* text : {L"C:\\Mock", L"\\SystemRoots", L"\\REGISTRY\\USER\\S-1-other",
                              L"\\REGISTRY\\USER\\S-1-mock0\\a", L"x\\Device\\Mock1\\a",
                              L"\\REGISTRY\\MACHINE\\a", L""}) {
    none.See(text);
  }
  EXPECT_EQ(none.used(), PathNames{});
}

// A network path has no drive to look for again: one read of the names at the start is all.
TEST_F(QicWriterTest, NetworkPathsReadTheNamesOnce) {
  PathNames names{
      .drives = {{.letter = L'Z', .device = L"\\Device\\LanmanRedirector\\;Z:0\\server\\share"}}};
  std::size_t reads = 0;
  detail::PathNameUse use([&](std::wstring_view) {
    ++reads;
    return names;
  });
  for (const wchar_t* text : {L"\\Device\\Mup\\server\\share\\a", L"\\device\\MUP",
                              L"\\Device\\LanmanRedirector\\server\\share\\b"}) {
    use.See(text);
  }
  EXPECT_EQ(use.used(), PathNames{});
  use.See(L"\\Device\\LanmanRedirector\\;Z:0\\server\\share\\c");
  EXPECT_EQ(use.used(), names) << "a mapped drive";
  EXPECT_EQ(reads, 1U);
  use.See(L"\\Device\\MupMock\\d");
  EXPECT_EQ(reads, 2U);
}

TEST_F(QicWriterTest, NamesOverTheirLimitsAreLeftOut) {
  const std::wstring device = L"\\Device\\" + std::wstring(detail::kMostDeviceUnits, L'a');
  const PathNames names{.drives = {{.letter = L'C', .device = device}},
                        .windows_directory = std::wstring(detail::kMostFolderUnits + 1, L'a'),
                        .user_sid = std::wstring(detail::kMostSidUnits + 1, L'1')};
  detail::PathNameUse use([&names](std::wstring_view) { return PathNames(names); });
  use.See(device);
  use.See(L"\\SystemRoot\\a");
  use.See(L"\\REGISTRY\\USER\\" + names.user_sid);
  EXPECT_EQ(use.used(), PathNames{});
  PathNames many;
  detail::PathNameUse drives([&many](std::wstring_view missed) {
    if (!missed.empty()) {
      many.drives.push_back({.letter = L'C', .device = std::wstring(missed)});
    }
    return many;
  });
  for (std::size_t i = 0; i < detail::kMostDrives + 2; ++i) {
    drives.See(std::format(L"\\Device\\Mock{}", i));
  }
  EXPECT_EQ(drives.used().drives.size(), detail::kMostDrives);
}

// Each step of a save: before the header, between chunks, in a segment's strings, before the move.
TEST_F(QicWriterTest, ACanceledSaveLeavesTheTargetAndNoFileOfItsOwn) {
  EventStore store(test::SmallSegments());
  mock_.Append(store, 0, kSeveralSegments);
  constexpr std::array kOld{std::byte{'o'}, std::byte{'l'}, std::byte{'d'}};
  ASSERT_TRUE(native::WriteFileReplacing(Path(), kOld).has_value());
  enum class Step : std::uint8_t { kBefore, kRows, kStrings, kEnd };
  for (const Step step : {Step::kBefore, Step::kRows, Step::kStrings, Step::kEnd}) {
    std::stop_source stop;
    if (step == Step::kBefore) {
      stop.request_stop();
    }
    std::uint64_t last = 0;
    const auto names = [&](std::wstring_view missed) {
      if (step == Step::kStrings && !missed.empty()) {
        stop.request_stop();
      }
      return PathNames{};
    };
    const Result<QicFile> saved =
        QicWriter(test::MockFacts(), names)
            .Write(store.View(), Path(), stop.get_token(),
                   [&](std::uint64_t written, std::uint64_t total) {
                     last = written;
                     if (step == Step::kRows || (step == Step::kEnd && written == total)) {
                       stop.request_stop();
                     }
                   });
    ASSERT_FALSE(saved.has_value());
    EXPECT_EQ(saved.error().code(), kErrorCancelled);
    EXPECT_EQ(last == kSeveralSegments, step == Step::kEnd) << "a canceled save goes on";
    EXPECT_EQ(native::ReadFileCapped(Path(), kMostBytes).value_or(std::vector<std::byte>()),
              std::vector<std::byte>(kOld.begin(), kOld.end()));
    EXPECT_EQ(FilesIn(folder_), 1U);
  }
}

// The second writer takes the temporary name first or is refused it. Whoever ends well has written
// a whole file.
TEST_F(QicWriterTest, TwoWritersOfOneTargetLeaveWholeFilesOnly) {
  EventStore store(test::SmallSegments());
  mock_.Append(store, 0, kSeveralSegments);
  std::vector<Result<QicFile>> saved;
  const auto save_second = [&](std::uint64_t, std::uint64_t) {
    if (saved.empty()) {
      saved.push_back(QicWriter(test::MockFacts()).Write(store.View(), Path(), {}, &NoProgress));
    }
  };
  Result<QicFile> first = QicWriter(test::MockFacts()).Write(store.View(), Path(), {}, save_second);
  saved.push_back(std::move(first));
  ASSERT_EQ(saved.size(), 2U);
  EXPECT_TRUE(saved.front().has_value() || saved.back().has_value());
  for (const Result<QicFile>& written : saved) {
    if (written) {
      const Result<LoadedCapture> loaded = QicReader().Load(written->path, {});
      ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
      EXPECT_EQ(loaded->rows.end(), kSeveralSegments);
    }
  }
  EXPECT_EQ(FilesIn(folder_), 1U);
}

TEST_F(QicWriterTest, WhatTheFormatDoesNotHoldIsRefusedAndLeavesNoFile) {
  EventStore store{StoreLimits{}};
  store.Append({.fields = {.time = test::kMockCounter}});
  store.Append({.fields = {.time = -1}});
  Result<QicFile> saved = QicWriter(test::MockFacts()).Write(store.View(), Path(), {}, &NoProgress);
  ASSERT_FALSE(saved.has_value());
  EXPECT_EQ(saved.error().code(), kErrorInvalidData);
  EXPECT_NE(saved.error().operation().find(L"row 1"), std::wstring::npos);
  CaptureFacts facts = test::MockFacts();
  facts.clock.frequency = 0;
  saved = QicWriter(facts).Write(StoreView(), Path(), {}, &NoProgress);
  ASSERT_FALSE(saved.has_value());
  EXPECT_EQ(saved.error().code(), kErrorInvalidData);
  EXPECT_FALSE(
      QicWriter(test::MockFacts())
          .Write(StoreView(), (folder_.path() / L"none" / L"a.qic").wstring(), {}, &NoProgress)
          .has_value());
  EXPECT_EQ(FilesIn(folder_), 0U);
}

TEST_F(QicWriterTest, ALongReasonIsCut) {
  CaptureFacts facts = test::MockFacts();
  facts.reason.assign(detail::kMostReasonUnits + 1, L'a');
  ASSERT_TRUE(QicWriter(facts).Write(StoreView(), Path(), {}, &NoProgress).has_value());
  const Result<LoadedCapture> loaded = QicReader().Load(Path(), {});
  ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
  EXPECT_EQ(loaded->facts.reason.size(), detail::kMostReasonUnits);
}

}  // namespace
}  // namespace qi::capture
