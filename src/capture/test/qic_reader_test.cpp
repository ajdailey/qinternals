// QicReader over files made wrong: every cut and every changed byte of a small file, each field
// outside its limit with hashes that fit, damaged compression, the limits, and a stop.

#include "qi/capture/qic_reader.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "mock_capture.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/event.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_writer.h"
#include "qi/capture/string_pool.h"
#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/files.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qic_changes.h"
#include "qic_format.h"
#include "qic_index.h"
#include "qic_parts.h"
#include "qic_segment_reader.h"

namespace qi::capture {
namespace {

namespace field = test::field;
using detail::IndexEntry;
using detail::SectionCoding;
using detail::SectionKind;
using test::ChangeEntry;
using test::FieldAt;
using test::QicFaults;
using test::QicPart;
using test::QicParts;
using test::SetBytes;
using Bytes = std::vector<std::byte>;

constexpr std::uint32_t kErrorFileNotFound = 2;
constexpr std::uint32_t kErrorBadFormat = 11;
constexpr std::uint32_t kErrorSharingViolation = 32;
constexpr std::uint32_t kErrorFileTooLarge = 223;
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint32_t kErrorUnknownRevision = 1305;
constexpr std::uint32_t kErrorFileCorrupt = 1392;
constexpr std::byte kAllBits{0xFF};
constexpr std::uint64_t kMostBytes = std::uint64_t{64} << 20;

// The bytes of the file that `count` mock rows give.
[[nodiscard]] Bytes FileOf(std::uint32_t count, const StoreLimits& limits) {
  const test_support::ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"mock.qic").wstring();
  EventStore store(limits);
  test::MockRows().Append(store, 0, count);
  const auto names = [](std::wstring_view) {
    return PathNames{.drives = {{.letter = L'C', .device = L"\\Device\\Mock1"}}};
  };
  const Result<QicFile> saved =
      QicWriter(test::MockFacts(), names)
          .Write(store.View(), path, {}, [](std::uint64_t, std::uint64_t) {});
  EXPECT_TRUE(saved.has_value()) << saved.error().ToString();
  return native::ReadFileCapped(path, kMostBytes).value_or(Bytes());
}

// The code and the text of the load's error; 0 for a file that loads.
struct Outcome {
  std::uint32_t code = 0;
  std::wstring text{};
};
[[nodiscard]] Outcome Load(std::span<const std::byte> file, const QicLimits& limits = {}) {
  const Result<LoadedCapture> loaded = QicReader(limits).Load(file, {});
  return loaded ? Outcome{}
                : Outcome{.code = loaded.error().code(), .text = loaded.error().operation()};
}

// A file with one row of each kind.
class QicReaderTest : public ::testing::Test {
 public:
  void SetUp() override { ASSERT_EQ(Load(QicParts(file_).File()).code, 0U); }

  const Bytes file_ = FileOf(static_cast<std::uint32_t>(kEventKinds) * 2, StoreLimits{});
};

TEST_F(QicReaderTest, AFileCutAnywhereIsRefused) {
  for (const Bytes& file : {file_, QicParts(file_).File()}) {
    for (std::size_t size = 0; size < file.size() && !HasFailure(); ++size) {
      const Outcome outcome = Load(std::span(file).first(size));
      EXPECT_EQ(outcome.code, size < detail::kPreambleBytes ? kErrorBadFormat : kErrorFileCorrupt)
          << size;
    }
    Bytes longer = file;
    longer.push_back(std::byte{0});
    EXPECT_EQ(Load(longer).code, kErrorFileCorrupt);
  }
}

TEST_F(QicReaderTest, EveryChangedByteIsFound) {
  for (std::size_t at = 0; at < file_.size() && !HasFailure(); ++at) {
    for (const std::byte change : {std::byte{0x01}, std::byte{0x80}, kAllBits}) {
      Bytes changed = file_;
      changed.at(at) ^= change;
      EXPECT_NE(Load(changed).code, 0U) << at;
    }
  }
}

TEST_F(QicReaderTest, AnotherFileAndAnotherVersionHaveTheirOwnErrors) {
  Bytes other = file_;
  other.front() = std::byte{'X'};
  EXPECT_EQ(Load(other).code, kErrorBadFormat);
  for (const std::uint32_t version : {0U, 2U}) {
    Bytes changed = file_;
    SetBytes(changed, field::header::kVersion, version);
    // Nothing past the first 16 bytes has a meaning here.
    const Outcome outcome = Load(std::span(changed).first(detail::kPreambleBytes));
    EXPECT_EQ(outcome.code, kErrorUnknownRevision);
    EXPECT_NE(outcome.text.find(L"version " + std::to_wstring(version)), std::wstring::npos);
  }
}

// A file whose sections end before `count` of them, with an index and a trailer that fit.
TEST_F(QicReaderTest, AFileWithoutItsLastSectionsIsRefused) {
  const std::size_t sections = QicParts(file_).all().size();
  for (std::size_t count = 1; count < sections; ++count) {
    QicParts parts(file_);
    parts.all().resize(count);
    EXPECT_EQ(Load(parts.File()).code, kErrorFileCorrupt) << count;
  }
}

void ExpectRefused(const Bytes& file, const std::vector<test::Change>& changes) {
  for (const test::Change& change : changes) {
    QicParts parts(file);
    QicFaults faults;
    change.make(parts, faults);
    const Outcome outcome = Load(parts.File(faults));
    EXPECT_EQ(outcome.code, kErrorFileCorrupt) << change.name;
    EXPECT_NE(outcome.text.find(change.text), std::wstring::npos)
        << change.name << ": " << std::string(outcome.text.begin(), outcome.text.end());
    EXPECT_NE(outcome.text.find(L"at offset "), std::wstring::npos) << change.name;
  }
}

TEST_F(QicReaderTest, AHeaderFieldOutsideItsLimitIsRefused) {
  ExpectRefused(file_, test::HeaderChanges());
}
TEST_F(QicReaderTest, AnIndexThatDoesNotFitTheFileIsRefused) {
  ExpectRefused(file_, test::IndexChanges());
}
TEST_F(QicReaderTest, ARecordOutsideItsTablesIsRefused) {
  ExpectRefused(file_, test::RecordChanges());
}

// More entries than the file has bytes, at an offset below 0.
TEST_F(QicReaderTest, AnIndexBeforeTheFileIsRefused) {
  Bytes file = file_;
  const std::uint64_t at = file.size() - detail::kTrailerBytes;
  const std::uint64_t index = std::uint64_t{detail::kMostSections} * detail::kIndexEntryBytes;
  ASSERT_GT(index, at);
  const std::span<std::byte> trailer = std::span(file).last(detail::kTrailerBytes);
  SetBytes(trailer, field::trailer::kEntries, detail::kMostSections);
  SetBytes(trailer, field::trailer::kOffset, at - index);
  const Outcome outcome = Load(file);
  EXPECT_EQ(outcome.code, kErrorFileCorrupt);
  EXPECT_NE(outcome.text.find(L"place of the index"), std::wstring::npos);
}

// The limits themselves are inside.
TEST_F(QicReaderTest, AFieldAtItsLimitIsRead) {
  QicParts parts(file_);
  Bytes& header = parts.First(SectionKind::kHeader).content;
  SetBytes(header, field::header::kArchitecture, 2);
  SetBytes(header, field::header::kOffset, detail::kMostOffsetMinutes);
  SetBytes(header, field::header::kSystemTime, detail::kMostSystemTime);
  Bytes& counts = parts.First(SectionKind::kCounts).content;
  SetBytes(counts, field::counts::kFirst, detail::kMostRowNumber);
  SetBytes(counts, field::counts::kDiscarded, detail::kMostRowNumber);
  SetBytes(counts, field::counts::kFirstLoss, detail::kMostLosses);
  SetBytes(counts, field::counts::kElapsed, detail::kMostElapsed);
  const std::int64_t farthest = (test::kMockFrequency * detail::kMostSeconds) - 1;
  FieldAt duration = field::row::kDuration;  // Of row 1.
  duration.at += detail::kRowBytes;
  SetBytes(parts.First(SectionKind::kChunk).content, duration,
           static_cast<std::uint64_t>(farthest));
  const Result<LoadedCapture> loaded = QicReader().Load(parts.File(), {});
  ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
  EXPECT_EQ(loaded->rows.first(), detail::kMostRowNumber);
  const std::optional<EventRow> row = loaded->rows.At(loaded->rows.first() + 1);
  EXPECT_EQ(row ? row->event().duration : 0, farthest);
  EXPECT_FALSE(test::CsvOf(loaded->rows, test::FormatOf(loaded->facts)).empty());
}

// Far more content than the index says, which the decompressor must not write.
TEST_F(QicReaderTest, ADecompressionBombIsRefused) {
  const Result<native::Compressor> compressor = native::Compressor::Create();
  ASSERT_TRUE(compressor.has_value());
  const Bytes zeros(detail::kSectionBytes);
  Bytes packed(zeros.size());
  const auto size = compressor->Compress(zeros, packed);
  ASSERT_TRUE(size.has_value() && size->has_value());
  packed.resize(size->value_or(0));
  for (const std::size_t said : {packed.size() + 1, zeros.size() - 1}) {
    QicParts parts(file_);
    parts.First(SectionKind::kNames).content = packed;
    QicFaults faults;
    ChangeEntry(SectionKind::kNames, [said](IndexEntry& entry) {
      entry.coding = SectionCoding::kCompressed;
      entry.length = static_cast<std::uint32_t>(said);
    })(parts, faults);
    const Outcome outcome = Load(parts.File(faults));
    EXPECT_EQ(outcome.code, kErrorFileCorrupt);
    EXPECT_NE(outcome.text.find(L"not decompressed"), std::wstring::npos);
  }
}

TEST_F(QicReaderTest, DamagedCompressionWithAFittingHashIsRefusedOrHarmless) {
  const Result<native::Compressor> compressor = native::Compressor::Create();
  ASSERT_TRUE(compressor.has_value());
  const Bytes strings = QicParts(file_).First(SectionKind::kStrings).content;
  Bytes packed(strings.size());
  const auto size = compressor->Compress(strings, packed);
  ASSERT_TRUE(size.has_value() && size->has_value());
  packed.resize(size->value_or(0));
  for (std::size_t at = 0; at < packed.size(); ++at) {
    QicParts parts(file_);
    parts.First(SectionKind::kStrings).content = packed;
    parts.First(SectionKind::kStrings).content.at(at) ^= kAllBits;
    QicFaults faults;
    ChangeEntry(SectionKind::kStrings, [&strings](IndexEntry& entry) {
      entry.coding = SectionCoding::kCompressed;
      entry.length = static_cast<std::uint32_t>(strings.size());
    })(parts, faults);
    const Outcome outcome = Load(parts.File(faults));
    EXPECT_TRUE(outcome.code == 0 || outcome.code == kErrorFileCorrupt) << at;
  }
}

TEST_F(QicReaderTest, AFilePastTheLimitsIsRefused) {
  std::uint64_t content = 0;
  QicParts parts(file_);
  for (const QicPart& part : parts.all()) {
    content += part.content.size();
  }
  EXPECT_EQ(Load(file_, {.content_bytes = content}).code, 0U);
  EXPECT_EQ(Load(file_, {.content_bytes = content - 1}).code, kErrorFileTooLarge);
  const Result<LoadedCapture> loaded = QicReader().Load(file_, {});
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded->retained.segments, sizeof(EventSegment));
  // And the ordinals of the strings, with 0's.
  const std::uint64_t retained =
      loaded->retained.Total() +
      (sizeof(StringId) * (parts.First(SectionKind::kStrings).entry.count + std::uint64_t{1}));
  EXPECT_EQ(Load(file_, {.retained_bytes = retained}).code, 0U);
  EXPECT_EQ(Load(file_, {.retained_bytes = retained - 1}).code, kErrorFileTooLarge);
  // Tables past the limit end the load before a chunk is read.
  parts.First(SectionKind::kChunk).content.back() = kAllBits;
  EXPECT_EQ(Load(parts.File(), {.retained_bytes = 1}).code, kErrorFileTooLarge);
}

// A section of one string after one of as many as fit doubles the ordinals' table: the old and the
// new one are then in memory, more than the segment has at its end.
TEST_F(QicReaderTest, TheRoomToGrowTheStringsTableIsCounted) {
  constexpr std::uint32_t kStrings = detail::kSectionBytes / detail::kLeastStringBytes;
  constexpr std::uint64_t kNewTable = std::uint64_t{kStrings} * 2 * sizeof(StringId);
  QicParts parts(file_);
  QicPart many = parts.First(SectionKind::kStrings);
  many.content.clear();
  detail::ByteWriter to(many.content);
  for (std::uint32_t i = 0; i < kStrings; ++i) {
    to.PutText(L"a");
  }
  many.entry.count = kStrings;
  QicPart one = many;
  one.entry.count = 1;
  one.content.resize(detail::kLeastStringBytes);
  parts.all().insert(parts.all().end() - 1, {many, one});
  const Bytes file = parts.File();
  const Result<LoadedCapture> loaded = QicReader().Load(file, {});
  ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
  const StoreBytes& retained = loaded->retained;
  const std::uint64_t grown = retained.segments + retained.strings + (kNewTable * 3 / 2);
  ASSERT_GT(grown, retained.Total() + kNewTable + (kNewTable / 8));
  EXPECT_EQ(Load(file, {.retained_bytes = grown - 1}).code, kErrorFileTooLarge);
  EXPECT_EQ(Load(file, {.retained_bytes = grown + (kNewTable / 8)}).code, 0U);
}

// Every segment takes blocks of its own, however few rows it has.
TEST_F(QicReaderTest, ManySmallSegmentsAreCountedWhole) {
  constexpr std::uint32_t kSegments = 200;
  QicParts parts(file_);
  std::vector<QicPart>& all = parts.all();
  const std::vector<QicPart> segment(all.begin() + 2, all.end() - 1);
  for (std::uint32_t i = 1; i < kSegments; ++i) {
    std::vector<QicPart> next = segment;
    std::ranges::for_each(next, [i](QicPart& part) { part.entry.segment = i; });
    all.insert(all.end() - 1, next.begin(), next.end());
  }
  SetBytes(parts.First(SectionKind::kCounts).content, field::counts::kRows,
           kSegments * kEventKinds * 2);
  const Bytes file = parts.File();
  const Result<LoadedCapture> loaded = QicReader().Load(file, {});
  ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
  EXPECT_EQ(loaded->rows.end(), kSegments * kEventKinds * 2);
  EXPECT_GT(loaded->retained.Total(), std::uint64_t{kSegments} * StringPool::kBlockBytes);
  EXPECT_EQ(Load(file, {.retained_bytes = loaded->retained.Total() / 2}).code, kErrorFileTooLarge);
}

// A segment has room for 65,536 processes; the file names one more.
TEST_F(QicReaderTest, ATableWithoutRoomIsRefused) {
  constexpr std::size_t kInAPart = detail::kSectionBytes / detail::kProcessBytes;
  QicParts parts(file_);
  QicPart full;
  full.entry = parts.First(SectionKind::kProcesses).entry;
  full.entry.count = kInAPart;
  full.content.resize(kInAPart * detail::kProcessBytes);
  const auto at =
      parts.all().begin() + (&parts.First(SectionKind::kProcesses) - parts.all().data());
  parts.all().insert(at, 2, full);
  const Outcome outcome = Load(parts.File());
  EXPECT_EQ(outcome.code, kErrorFileCorrupt);
  EXPECT_NE(outcome.text.find(L"record"), std::wstring::npos);
}

TEST_F(QicReaderTest, AStopEndsTheLoadBeforeTheNextSection) {
  std::stop_source stopped;
  stopped.request_stop();
  const Result<LoadedCapture> loaded = QicReader().Load(file_, stopped.get_token());
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code(), kErrorCancelled);

  std::stop_source stop;
  const std::stop_token token = stop.get_token();
  int reads = 0;
  const detail::QicSource source{
      .size = file_.size(), .read = [&](native::ByteRange range) -> Result<Bytes> {
        ++reads;
        const auto bytes = std::span(file_).subspan(range.offset, range.count);
        return Bytes(bytes.begin(), bytes.end());
      }};
  const Result<std::vector<IndexEntry>> index = detail::ReadIndex(source, kMostBytes);
  ASSERT_TRUE(index.has_value());
  Result<native::Decompressor> decompressor = native::Decompressor::Create();
  ASSERT_TRUE(decompressor.has_value());
  detail::SectionLoader loader(source, *std::move(decompressor), token);
  EXPECT_TRUE(loader.Load(index->at(0)).has_value());
  stop.request_stop();
  const int before = reads;
  EXPECT_FALSE(loader.Load(index->at(1)).has_value());
  EXPECT_EQ(reads, before);
}

// The source gives fewer bytes than its size: another program has cut the file.
TEST_F(QicReaderTest, AFileThatEndsWhileItIsReadIsCorrupt) {
  const detail::QicSource source{
      .size = file_.size(), .read = [this](native::ByteRange range) -> Result<Bytes> {
        const auto bytes = std::span(file_).subspan(range.offset, range.count - 1);
        return Bytes(bytes.begin(), bytes.end());
      }};
  const Result<std::vector<IndexEntry>> index = detail::ReadIndex(source, kMostBytes);
  ASSERT_FALSE(index.has_value());
  EXPECT_EQ(index.error().code(), kErrorFileCorrupt);
  EXPECT_NE(index.error().operation().find(L"ends too early"), std::wstring::npos);
}

TEST_F(QicReaderTest, AFileThatIsNotThereOrIsBeingWrittenGivesTheOpensError) {
  const test_support::ScopedTempDir folder;
  const std::filesystem::path path = folder.path() / L"mock.qic";
  Result<LoadedCapture> loaded = QicReader().Load(path.wstring(), {});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code(), kErrorFileNotFound);
  const std::ofstream writer(path, std::ios::binary);
  loaded = QicReader().Load(path.wstring(), {});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code(), kErrorSharingViolation);
}

}  // namespace
}  // namespace qi::capture
