// The qic_load fuzz target: its committed corpus and the seeds this test makes with QicWriter,
// through the harness. The seeds go to fuzz-seeds under the preset's build directory for the
// gate's fuzz run.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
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

// The committed file is one of version 1, its sections uncompressed: the each_kind.qic that the
// next test writes. It loads in every later version, and today's writer gives the same content.
TEST(QicFuzzTest, TheCommittedFileIsWhatTheWriterGives) {
  const Bytes committed = Read(std::filesystem::path(QI_QIC_LOAD_CORPUS) / L"each_kind.qic");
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
  const std::map<std::wstring, Bytes> seeds{{L"each_kind.qic", test::QicParts(each_kind).File()},
                                            {L"each_kind_compressed.qic", each_kind},
                                            {L"segments_compressed.qic", segments},
                                            {L"segments.qic", test::QicParts(segments).File()},
                                            {L"empty.qic", empty}};
  for (const auto& [name, bytes] : seeds) {
    EXPECT_TRUE(QicReader().Load(bytes, {}).has_value());
    Replay(bytes);
    WriteSeed(name, bytes);
  }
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
