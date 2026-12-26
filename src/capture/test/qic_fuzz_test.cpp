// The qic_load fuzz target: its committed corpus and the seeds this test makes with QicWriter,
// through the harness. The seeds go to fuzz-seeds under the preset's build directory for the
// gate's fuzz run.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "mock_capture.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_reader.h"
#include "qi/capture/qic_writer.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qic_format.h"
#include "qic_load_input.h"
#include "qic_parts.h"

namespace qi::capture {
namespace {

using Bytes = std::vector<std::byte>;

constexpr std::uint64_t kMostBytes = std::uint64_t{64} << 20;
constexpr std::uint32_t kEachKind = static_cast<std::uint32_t>(kEventKinds);

[[nodiscard]] Bytes Read(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  Bytes bytes(chars.size());
  std::ranges::transform(chars, bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
  return bytes;
}

[[nodiscard]] Bytes Saved(std::uint32_t rows, const StoreLimits& limits) {
  const test_support::ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"mock.qic").wstring();
  EventStore store(limits);
  test::MockRows().Append(store, 0, rows);
  const auto names = [](std::wstring_view) {
    return PathNames{.drives = {{.letter = L'C', .device = L"\\Device\\Mock1"}},
                     .windows_directory = L"C:\\Mock"};
  };
  EXPECT_TRUE(QicWriter(test::MockFacts(), names)
                  .Write(store.View(), path, {}, [](std::uint64_t, std::uint64_t) {})
                  .has_value());
  return native::ReadFileCapped(path, kMostBytes).value_or(Bytes());
}

void Replay(const Bytes& bytes) {
  std::vector<std::uint8_t> input(bytes.size());
  std::ranges::transform(bytes, input.begin(),
                         [](std::byte byte) { return std::to_integer<std::uint8_t>(byte); });
  EXPECT_EQ(fuzz::QicLoadOneInput(input.data(), input.size()), 0);
}

void WriteSeed(const std::wstring& name, const Bytes& bytes) {
  const std::filesystem::path out(QI_QIC_LOAD_GENERATED);
  std::error_code error;
  std::filesystem::create_directories(out, error);
  ASSERT_FALSE(error) << out;
  std::ofstream file(out / name, std::ios::binary | std::ios::trunc);
  for (const std::byte byte : bytes) {
    file.put(static_cast<char>(byte));
  }
  EXPECT_TRUE(file.good()) << out / name;
}

TEST(QicFuzzTest, ReplaysTheCorpus) {
  std::size_t files = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_QIC_LOAD_CORPUS)) {
    Replay(Read(entry.path()));
    ++files;
  }
  EXPECT_GT(files, 0U);
}

// The committed file has its sections uncompressed: the each_kind.bin that the next test writes. A
// format that changes needs it written again.
TEST(QicFuzzTest, TheCommittedFileIsWhatTheWriterGives) {
  const Bytes committed = Read(std::filesystem::path(QI_QIC_LOAD_CORPUS) / L"each_kind.bin");
  const Result<LoadedCapture> loaded = QicReader().Load(committed, {});
  ASSERT_TRUE(loaded.has_value()) << loaded.error().ToString();
  EXPECT_EQ(loaded->rows.end(), kEachKind);
  EXPECT_TRUE(test::QicParts(Saved(kEachKind, StoreLimits{})).File() == committed);
}

TEST(QicFuzzTest, TheGeneratedSeedsLoadAndAreWritten) {
  constexpr std::uint32_t kSeveralSegments = 4000;
  constexpr StoreLimits kTiny{.bytes = 0, .chunk_bytes = 16'384, .segment_chunks = 2};
  const Bytes each_kind = Saved(kEachKind, StoreLimits{});
  const Bytes segments = Saved(kSeveralSegments, kTiny);
  const Bytes empty = Saved(0, StoreLimits{});
  const std::map<std::wstring, Bytes> seeds{{L"each_kind.bin", test::QicParts(each_kind).File()},
                                            {L"each_kind_compressed.bin", each_kind},
                                            {L"segments_compressed.bin", segments},
                                            {L"segments.bin", test::QicParts(segments).File()},
                                            {L"empty.bin", empty}};
  for (const auto& [name, bytes] : seeds) {
    EXPECT_TRUE(QicReader().Load(bytes, {}).has_value());
    Replay(bytes);
    WriteSeed(name, bytes);
  }
}

// The mutator's file: the change alone differs, and it meets the check of its record.
TEST(QicFuzzTest, AChangedSectionGivesAFileThatFits) {
  const Bytes packed = Saved(kEachKind, StoreLimits{});
  const Bytes stored = test::QicParts(packed).File();
  const std::size_t sections = test::QicParts(packed).all().size();
  std::size_t refused = 0;
  for (std::size_t pick = 0; pick < sections; ++pick) {
    EXPECT_TRUE(fuzz::WithChangedSection(packed, pick, [](std::span<std::byte>) {}) == stored);
    const Bytes changed = fuzz::WithChangedSection(packed, pick, [](std::span<std::byte> content) {
      const auto end = content.last(std::min<std::size_t>(content.size(), 4));
      std::ranges::transform(end, end.begin(), std::bit_not());
    });
    ASSERT_EQ(changed.size(), stored.size());
    EXPECT_FALSE(changed == stored);
    const Result<LoadedCapture> loaded = QicReader().Load(changed, {});
    refused += loaded ? 0U : 1U;
    EXPECT_TRUE(loaded || loaded.error().operation().find(L"hash") == std::wstring::npos);
  }
  EXPECT_GT(refused, 0U);
  EXPECT_TRUE(fuzz::WithChangedSection(Bytes(3), 0, [](std::span<std::byte>) {}).empty());
}

// A reader that lets a number past its table through ends the target.
TEST(QicFuzzTest, ANumberPastItsTableIsSafeInTheTarget) {
  constexpr std::size_t kFirstChunk = 2;  // After the header and the counts.
  constexpr test::FieldAt kProcess{.at = detail::kRowBytes + test::field::row::kProcess.at,
                                   .width = test::field::row::kProcess.width};
  Replay(fuzz::WithChangedSection(
      Saved(kEachKind, StoreLimits{}), kFirstChunk,
      [&](std::span<std::byte> content) { test::SetBytes(content, kProcess, kEachKind); }));
}

// A changed byte of a resealed file passes the hashes and meets the check behind them.
TEST(QicFuzzTest, ResealedGivesHashesThatFit) {
  Bytes file = test::QicParts(Saved(kEachKind, StoreLimits{})).File();
  EXPECT_TRUE(fuzz::Resealed(file) == file);
  test::SetBytes(file, test::field::header::kArchitecture, 3);
  Result<LoadedCapture> loaded = QicReader().Load(file, {});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_NE(loaded.error().operation().find(L"the hash"), std::wstring::npos);
  loaded = QicReader().Load(fuzz::Resealed(file), {});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_NE(loaded.error().operation().find(L"outside its limit"), std::wstring::npos);
  for (const std::size_t size :
       {std::size_t{0}, std::size_t{55}, std::size_t{56}, file.size() / 2}) {
    const std::span<const std::byte> cut = std::span(file).last(size);
    Replay(Bytes(cut.begin(), cut.end()));
  }
}

}  // namespace
}  // namespace qi::capture
