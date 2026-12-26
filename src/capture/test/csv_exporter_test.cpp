// CsvExporter: the file's bytes, its time column, an export beside a ring that releases, and the
// exports that leave no file.

#include "qi/capture/csv_exporter.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "csv_rows.h"
#include "mock_modules.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/replacing_file.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::capture {
namespace {

using test_support::ScopedTempDir;

constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::size_t kMostBytes = std::size_t{64} << 20;
constexpr std::int64_t kFrequency = 10'000'000;
// 2026-12-22 10:00:00 UTC.
constexpr std::uint64_t kStartTime = 134'424'072'000'000'000;
constexpr std::int64_t kStartCounter = 5'000'000;
constexpr std::uint32_t kPid = 4000;
constexpr std::uint32_t kTid = 8;
constexpr std::int32_t kOneHour = 60;

[[nodiscard]] CsvFormat Format() {
  return {.clock = {.frequency = kFrequency, .counter = kStartCounter, .system_time = kStartTime},
          .offset_minutes = kOneHour};
}

[[nodiscard]] ProcessInfo MockProcess() {
  return {.id = 1,
          .key = {.pid = kPid, .create_time = 1},
          .parent_pid = 4,
          .image = L"\\Device\\Mock\\a,b.exe",
          .command_line = L"mock \"x\" -y"};
}

[[nodiscard]] std::string BytesAt(const std::wstring& path) {
  const Result<std::vector<std::byte>> read = native::ReadFileCapped(path, kMostBytes);
  EXPECT_TRUE(read.has_value());
  std::string text;
  if (read) {
    std::ranges::transform(*read, std::back_inserter(text),
                           [](std::byte b) { return static_cast<char>(b); });
  }
  return text;
}

[[nodiscard]] std::size_t FilesIn(const ScopedTempDir& folder) {
  return static_cast<std::size_t>(
      std::distance(std::filesystem::directory_iterator(folder.path()), {}));
}

[[nodiscard]] Result<CsvFile> Write(const CsvFormat& format, const StoreView& rows,
                                    const std::wstring& path, const std::stop_token& stop = {}) {
  return CsvExporter(format).Write(rows, path, stop,
                                   [](std::uint64_t /*written*/, std::uint64_t /*total*/) {});
}

// A comma, a quote, a line break, text outside ASCII, a formula, a gap marker, a partial path, a
// missing path, result and completion.
TEST(CsvExporterTest, TheFileHasTheseBytes) {
  const ProcessInfo process = MockProcess();
  ProcessInfo child = process;
  child.id = 2;
  child.image = L"=mock.exe";
  child.command_line = L"mock \u00e9";
  child.command_line_cut = true;
  constexpr std::int64_t kDuration = 12'345'678;
  constexpr std::uint64_t kOffset = 16;
  constexpr std::uint32_t kLength = 5;
  const ModuleInfo module{
      .id = 1, .base = 0x1000, .size = 0x1000, .path = L"\\Device\\Mock\\m,1.dll"};
  constexpr std::array<std::uint64_t, 2> kStack{0x1A2B, 0xFFFF'F800'0000'0010};
  const test::OneModule modules(module);
  EventStore store{StoreLimits{}};
  store.Append({.fields = {.time = kStartCounter + 1,
                           .duration = kDuration,
                           .value = kOffset,
                           .value2 = 4,
                           .tid = kTid,
                           .size = kLength,
                           .kind = EventKind::kFileWrite,
                           .flags = event_flag::kHasStatus},
                .process = &process,
                .path = L"\\Device\\Mock\\line\nbreak \u4e2d.txt",
                .stack = {.addresses = kStack, .modules = &modules}});
  store.Append({.fields = {.time = kStartCounter + 2, .value = 3, .kind = EventKind::kDropped}});
  store.Append({.fields = {.time = kStartCounter + kFrequency,
                           .tid = kTid,
                           .info = 2,
                           .kind = EventKind::kRegQueryValue,
                           .flags = event_flag::kPartialPath},
                .process = &process,
                .path = L"Flag \"word\""});
  store.Append({.fields = {.time = kStartCounter + kFrequency,
                           .kind = EventKind::kFileRead,
                           .flags = event_flag::kUnpaired},
                .process = &process});
  store.Append({.fields = {.time = kStartCounter + (kFrequency * 2),
                           .tid = kTid + 1,
                           .info2 = kPid,
                           .kind = EventKind::kProcessStart,
                           .flags = event_flag::kCutCommandLine | event_flag::kCutDetail},
                .process = &child,
                .path = L"\\Device\\Mock\\=mock.exe",
                .detail = L"mock \u00e9"});
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"rows.csv").wstring();
  const Result<CsvFile> written = Write(Format(), store.View(), path);
  ASSERT_TRUE(written.has_value()) << written.error().ToString();
  EXPECT_EQ(written->rows, 5U);
  EXPECT_EQ(written->path, path);
  EXPECT_EQ(
      BytesAt(path),
      "Time (UTC+01:00),Process,PID,TID,Operation,Path,Result,Detail,Duration,Parent PID,"
      "Command Line,Stack\r\n"
      "2026-12-22 11:00:00.0000001,\"a,b.exe\",4000,8,WriteFile,"
      "\"\\Device\\Mock\\line\nbreak \xE4\xB8\xAD.txt\",SUCCESS,"
      "\"Offset: 16; Length: 5; Transferred: 4\",1.2345678,,,"
      "\"m,1.dll+0xA2B; 0xFFFFF80000000010\"\r\n"
      "2026-12-22 11:00:00.0000002,,,,,,,3 events dropped (buffer full),,,,\r\n"
      "2026-12-22 11:00:01.0000000,\"a,b.exe\",4000,8,RegQueryValue,"
      "\"(not captured)\\Flag \"\"word\"\"\",(not captured),"
      "\"Class: 2; Query result: (not captured)\",,,,\r\n"
      "2026-12-22 11:00:01.0000000,\"a,b.exe\",4000,0,ReadFile,(not captured),(no completion),"
      "\"Offset: 0; Length: 0\",,,,\r\n"
      "2026-12-22 11:00:02.0000000,'=mock.exe,4000,9,Process Start,\\Device\\Mock\\=mock.exe,"
      "(not captured),\"Parent PID: 4000; Command line: mock \xC3\xA9 (cut short)\",,4,"
      "mock \xC3\xA9 (cut short),\r\n");
}

[[nodiscard]] std::string OneRow(const CsvFormat& format, const EventDraft& draft) {
  EventStore store{StoreLimits{}};
  store.Append(draft);
  const std::optional<EventRow> row = store.View().At(0);
  std::string line = row ? "" : "no row";
  if (row) {
    detail::CsvRows(format).Append(*row, line);
  }
  return line;
}

TEST(CsvExporterTest, ACaptureWithoutStacksHasNoStackColumn) {
  constexpr std::int32_t kMinus930 = -570;
  CsvFormat format = Format();
  format.stacks = false;
  format.offset_minutes = kMinus930;
  const std::wstring header = CsvExporter(format).Header();
  EXPECT_TRUE(header.starts_with(L"Time (UTC-09:30),"));
  EXPECT_TRUE(header.ends_with(L",Parent PID,Command Line"));
  const ProcessInfo process = MockProcess();
  EXPECT_EQ(OneRow(format,
                   {.fields = {.time = kStartCounter, .value = 7, .kind = EventKind::kThreadCreate},
                    .process = &process}),
            "2026-12-22 00:30:00.0000000,\"a,b.exe\",4000,0,Thread Create,,(not captured),"
            "Thread ID: 7,,,");
  EXPECT_EQ(OneRow(format, {.fields = {.time = kStartCounter, .value = 1}}),
            "2026-12-22 00:30:00.0000000,,,,,,,1 event dropped (buffer full),,,");
}

// Days after the clock was read, where the counts times 10,000,000 pass 64 bits, and before it.
TEST(CsvExporterTest, ATimeIsRightFarFromTheClockAndBeforeIt) {
  constexpr std::int64_t kFast = 3'000'000'000;
  constexpr std::int64_t kThreeDays = kFast * 3 * 86'400;
  CsvFormat format = Format();
  format.clock.frequency = kFast;
  format.offset_minutes = 0;
  constexpr std::size_t kTimeLength = 27;
  const auto time_of = [&format](std::int64_t counter) {
    return OneRow(format, {.fields = {.time = counter, .value = 1}}).substr(0, kTimeLength);
  };
  EXPECT_EQ(time_of(kStartCounter + kThreeDays + 300), "2026-12-25 10:00:00.0000001");
  EXPECT_EQ(time_of(kStartCounter - 300), "2026-12-22 09:59:59.9999999");
}

// The path and a rename's new path are shown as the caller gives them, a command line is not a
// path.
TEST(CsvExporterTest, PathsTakeTheCallersForm) {
  CsvFormat format = Format();
  format.stacks = false;
  format.path_text = [](std::wstring_view path) { return L"<" + std::wstring(path) + L">"; };
  const ProcessInfo process = MockProcess();
  EXPECT_EQ(OneRow(format, {.fields = {.time = kStartCounter,
                                       .kind = EventKind::kFileRename,
                                       .flags = event_flag::kHasStatus},
                            .process = &process,
                            .path = L"\\Device\\a",
                            .detail = L"\\Device\\b"}),
            "2026-12-22 11:00:00.0000000,\"a,b.exe\",4000,0,RenameFile,<\\Device\\a>,SUCCESS,"
            "New path: <\\Device\\b>,,,");
  const std::string started = OneRow(
      format, {.fields = {.time = kStartCounter, .info2 = 4, .kind = EventKind::kProcessStart},
               .process = &process,
               .path = L"\\Device\\a",
               .detail = L"\\Device\\a -x"});
  EXPECT_TRUE(started.contains("Command line: \\Device\\a -x")) << started;
}

// Rows of many chunks and segments, each with its number as its thread.
class CsvExporterRingTest : public ::testing::Test {
 public:
  static constexpr std::uint32_t kRows = 60'000;

  void Fill(std::uint32_t from) {
    for (std::uint32_t row = from; row < from + kRows; ++row) {
      store_.Append(
          {.fields = {.time = kStartCounter + row, .tid = row, .kind = EventKind::kFileRead},
           .process = &process_,
           .path = L"\\Device\\Mock\\row.txt"});
    }
  }

  ProcessInfo process_ = MockProcess();
  EventStore store_{
      StoreLimits{.bytes = 0, .chunk_bytes = std::size_t{64} << 10, .segment_chunks = 2}};
};

// The numbers in the TID column, in the file's order.
[[nodiscard]] std::vector<std::uint32_t> TidsOf(const std::string& csv) {
  constexpr std::string_view kPidField = ",4000,";
  std::vector<std::uint32_t> tids;
  for (std::size_t line = csv.find('\n') + 1; line < csv.size(); line = csv.find('\n', line) + 1) {
    const std::size_t pid = csv.find(kPidField, line);
    tids.push_back(static_cast<std::uint32_t>(std::stoul(csv.substr(pid + kPidField.size()))));
  }
  return tids;
}

// The ring wraps while the file is written: the view of the export's start keeps its rows.
TEST_F(CsvExporterRingTest, EveryRowOfTheStartIsWrittenWhileTheRingReleases) {
  Fill(0);
  const StoreView rows = store_.View();
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"rows.csv").wstring();
  std::uint32_t calls = 0;
  const Result<CsvFile> written =
      CsvExporter(Format()).Write(rows, path, {}, [&](std::uint64_t done, std::uint64_t total) {
        EXPECT_LE(done, total);
        ++calls;
        if (calls == 1) {
          Fill(kRows);
        }
      });
  ASSERT_TRUE(written.has_value());
  EXPECT_GT(calls, 2U) << "the file has more parts than one";
  EXPECT_GT(store_.View().first(), rows.end()) << "the ring released every row of the view";
  const std::vector<std::uint32_t> tids = TidsOf(BytesAt(path));
  ASSERT_EQ(tids.size(), rows.end() - rows.first());
  EXPECT_EQ(written->rows, tids.size());
  EXPECT_EQ(tids.front(), rows.first());
  EXPECT_EQ(tids.back(), kRows - 1);
  EXPECT_TRUE(std::ranges::is_sorted(tids));
}

// Canceled before the first row, between two parts and after the last row.
TEST_F(CsvExporterRingTest, ACanceledExportLeavesTheTargetAndNoFileOfItsOwn) {
  Fill(0);
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"rows.csv").wstring();
  constexpr std::array kOld{std::byte{'o'}, std::byte{'l'}, std::byte{'d'}};
  ASSERT_TRUE(native::WriteFileReplacing(path, kOld).has_value());
  const StoreView rows = store_.View();
  const std::uint64_t total = rows.end() - rows.first();
  for (const std::uint64_t at : {std::uint64_t{0}, std::uint64_t{1}, total}) {
    std::stop_source stop;
    if (at == 0) {
      stop.request_stop();
    }
    std::uint64_t last = 0;
    const Result<CsvFile> written = CsvExporter(Format()).Write(
        rows, path, stop.get_token(),
        [&stop, &last, at](std::uint64_t done, std::uint64_t /*total*/) {
          last = done;
          if (done >= at) {
            stop.request_stop();
          }
        });
    ASSERT_FALSE(written.has_value()) << at;
    EXPECT_EQ(written.error().code(), kErrorCancelled);
    EXPECT_EQ(last == total, at == total) << "a canceled export writes no more rows";
    EXPECT_EQ(BytesAt(path), "old");
    EXPECT_EQ(FilesIn(folder), 1U);
  }
}

// A folder cannot be replaced, as a file open in another program.
TEST_F(CsvExporterRingTest, ATargetThatCannotBeReplacedKeepsTheFileBesideIt) {
  Fill(0);
  const ScopedTempDir folder;
  const std::filesystem::path target = folder.path() / L"rows.csv";
  ASSERT_TRUE(std::filesystem::create_directory(target));
  const Result<CsvFile> written = Write(Format(), store_.View(), target.wstring());
  ASSERT_TRUE(written.has_value()) << written.error().ToString();
  EXPECT_EQ(written->path, (folder.path() / L"rows (2).csv").wstring());
  EXPECT_EQ(TidsOf(BytesAt(written->path)).size(), written->rows);
  EXPECT_TRUE(std::filesystem::is_directory(target));
  EXPECT_EQ(FilesIn(folder), 2U);
}

// Too little space: refused before the first byte by the estimate, and before a part once the
// volume fills while the file is written. The file at the path stays.
TEST_F(CsvExporterRingTest, AnExportThatWouldFillTheVolumeEndsAndKeepsTheOldFile) {
  constexpr std::uint32_t kErrorFileTooLarge = 223;
  constexpr std::uint64_t kLarge = std::uint64_t{1} << 40;
  constexpr CsvSpaceLimits kLimits{.always = 1, .kept = 1};
  Fill(0);
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"rows.csv").wstring();
  constexpr std::array kOld{std::byte{'o'}, std::byte{'l'}, std::byte{'d'}};
  ASSERT_TRUE(native::WriteFileReplacing(path, kOld).has_value());
  for (const int full_from :
       {1, 3}) {  // The calls of Space: before the estimate, then a part each.
    int asked = 0;
    int written = 0;
    Result<native::ReplacingFile> file = native::ReplacingFile::Create(
        path, {.before_step =
                   [&written](native::ReplacingStep /*step*/) {
                     ++written;
                     return std::uint32_t{0};
                   },
               .space =
                   [&asked, full_from] {
                     return native::VolumeSpace{.free = ++asked < full_from ? kLarge : 0,
                                                .total = kLarge};
                   }});
    ASSERT_TRUE(file.has_value()) << file.error().ToString();
    const Result<CsvFile> done =
        CsvExporter(Format(), nullptr, kLimits)
            .Write(store_.View(), *std::move(file), {},
                   [](std::uint64_t /*written*/, std::uint64_t /*total*/) {});
    ASSERT_FALSE(done.has_value());
    EXPECT_EQ(done.error().code(), kErrorFileTooLarge) << done.error().ToString();
    EXPECT_EQ(written, full_from == 1 ? 0 : 1);
    EXPECT_EQ(BytesAt(path), "old");
    EXPECT_EQ(FilesIn(folder), 1U);
  }
}

// Without limits, as for a recording: a file is written on a volume that says it has no space.
TEST_F(CsvExporterRingTest, WithoutLimitsTheSpaceIsNotAsked) {
  Fill(0);
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"rows.csv").wstring();
  int asked = 0;
  Result<native::ReplacingFile> file =
      native::ReplacingFile::Create(path, {.space = [&asked] {
                                      ++asked;
                                      return native::VolumeSpace{.free = 0, .total = 1};
                                    }});
  ASSERT_TRUE(file.has_value()) << file.error().ToString();
  const Result<CsvFile> done =
      CsvExporter(Format()).Write(store_.View(), *std::move(file), {},
                                  [](std::uint64_t /*written*/, std::uint64_t /*total*/) {});
  ASSERT_TRUE(done.has_value()) << done.error().ToString();
  EXPECT_EQ(asked, 0);
  EXPECT_EQ(done->path, path);
}

TEST_F(CsvExporterRingTest, AFailedExportLeavesNoFile) {
  Fill(0);
  const ScopedTempDir folder;
  EXPECT_FALSE(Write(Format(), store_.View(), (folder.path() / L"none" / L"rows.csv").wstring())
                   .has_value());
  EXPECT_EQ(FilesIn(folder), 0U);
}

}  // namespace
}  // namespace qi::capture
