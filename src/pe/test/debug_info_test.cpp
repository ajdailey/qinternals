// The CodeView reader over debug directories built in memory, and the PDB identity reader over MSF
// files built in memory (debug_builder.h): valid files, every truncation, and each malformation.

#include "qi/pe/debug_info.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "debug_builder.h"
#include "pe_builder.h"
#include "qi/pe/pe_image.h"

namespace qi::pe {
namespace {

using testing::BuildDebugImage;
using testing::BuildPdb;
using testing::Bytes;
using testing::DebugEntry;
using testing::kMockPdbAge;
using testing::kMockPdbGuid;
using testing::Put;
using testing::RsdsRecord;
namespace l = testing::pdb_layout;

constexpr std::uint32_t kNb10Signature = 0x3031424E;  // "NB10"
constexpr std::uint32_t kPogoType = 13;               // IMAGE_DEBUG_TYPE_POGO
constexpr std::size_t kCutRecord = 22;                // Into the age.
constexpr std::size_t kDebugDirectoryEntry = 6;
constexpr std::uint32_t kMockDirectoryRva = 0x1234;
constexpr std::uint32_t kMockDirectorySize = 56;
constexpr std::uint32_t kMaxBlockSize = 65536;
constexpr std::uint64_t kReadBound = 256;  // Bytes ReadPdbIdentity reads of the mock PDB.
constexpr std::uint32_t kAgeInfo = 5;
constexpr std::uint32_t kAgeDbi = 4;

// Reads ranges of `file`, recording each one; fewer bytes past its end.
class RecordingReader {
 public:
  explicit RecordingReader(const Bytes& file) : file_(&file) {}

  [[nodiscard]] ReadRange Reader() {
    return [this](FileRange range) -> Result<std::vector<std::byte>> {
      ranges_.push_back(range);
      const std::span<const std::byte> all(*file_);
      if (range.offset >= all.size()) {
        return std::vector<std::byte>();
      }
      const std::span<const std::byte> rest = all.subspan(static_cast<std::size_t>(range.offset));
      const std::span<const std::byte> part =
          rest.first(static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), range.size)));
      return std::vector<std::byte>(part.begin(), part.end());
    };
  }

  // Whether every range asked for lay inside the file.
  [[nodiscard]] bool AllInside() const {
    for (const FileRange& range : ranges_) {
      if (range.offset > file_->size() || file_->size() - range.offset < range.size) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] std::uint64_t BytesRead() const {
    std::uint64_t total = 0;
    for (const FileRange& range : ranges_) {
      total += range.size;
    }
    return total;
  }

 private:
  const Bytes* file_;
  std::vector<FileRange> ranges_;
};

[[nodiscard]] Result<PdbReference> ReferenceOf(const testing::DebugImage& image) {
  RecordingReader reader(image.file);
  Result<PdbReference> reference =
      ReadPdbReference(image.headers, image.file.size(), reader.Reader());
  EXPECT_TRUE(reader.AllInside());
  return reference;
}

[[nodiscard]] Result<PdbIdentity> IdentityOf(const Bytes& file) {
  RecordingReader reader(file);
  Result<PdbIdentity> identity = ReadPdbIdentity(file.size(), reader.Reader());
  EXPECT_TRUE(reader.AllInside());
  return identity;
}

[[nodiscard]] std::uint32_t CodeOf(const auto& result) {
  return result ? 0U : result.error().code();
}

TEST(DebugInfoTest, ReadsTheFileNameGuidAndAgeOfTheRecord) {
  const auto image = BuildDebugImage(
      {{.record = RsdsRecord(kMockPdbGuid, kMockPdbAge, "C:\\build\\out/mock.pdb")}});
  const Result<PdbReference> reference = ReferenceOf(image);
  ASSERT_TRUE(reference) << reference.error().ToString();
  EXPECT_EQ(reference->name, "mock.pdb");
  EXPECT_EQ(reference->guid, kMockPdbGuid);
  EXPECT_EQ(reference->age, kMockPdbAge);
}

TEST(DebugInfoTest, PassesOverOtherEntriesAndRecordFormats) {
  Bytes nb10;
  Put(nb10, 0, kNb10Signature);
  Put(nb10, 4, std::uint32_t{0});
  const auto image = BuildDebugImage({{.type = kPogoType, .record = Bytes(8)},
                                      {.record = nb10},
                                      {.record = RsdsRecord(kMockPdbGuid, 1, "second.pdb")}});
  const Result<PdbReference> reference = ReferenceOf(image);
  ASSERT_TRUE(reference) << reference.error().ToString();
  EXPECT_EQ(reference->name, "second.pdb");
  EXPECT_EQ(reference->age, 1U);
}

TEST(DebugInfoTest, NoDirectoryOrNoRecordIsNotFound) {
  EXPECT_EQ(CodeOf(ReferenceOf(BuildDebugImage({}))), kErrorNotFound);
  EXPECT_EQ(CodeOf(ReferenceOf(BuildDebugImage({{.type = kPogoType, .record = Bytes(8)}}))),
            kErrorNotFound);
}

TEST(DebugInfoTest, RefusesMalformedDirectoriesAndRecords) {
  const Bytes record = RsdsRecord(kMockPdbGuid, kMockPdbAge, "mock.pdb");
  auto outside = BuildDebugImage({{.record = record}});
  outside.headers.debug_directory.rva = testing::kDebugSectionRva + testing::kDebugSectionSize;
  EXPECT_EQ(CodeOf(ReferenceOf(outside)), kErrorBadExeFormat);

  auto past_file = BuildDebugImage({{.record = record}});
  past_file.file.resize(past_file.file.size() - 1);
  EXPECT_EQ(CodeOf(ReferenceOf(past_file)), kErrorBadExeFormat);

  Bytes no_nul = record;
  no_nul.pop_back();
  EXPECT_EQ(CodeOf(ReferenceOf(BuildDebugImage({{.record = no_nul}}))), kErrorBadExeFormat);

  EXPECT_EQ(CodeOf(ReferenceOf(BuildDebugImage(
                {{.record = RsdsRecord(kMockPdbGuid, kMockPdbAge, "C:\\build\\")}}))),
            kErrorBadExeFormat);

  Bytes cut(record.begin(), record.begin() + kCutRecord);
  EXPECT_EQ(CodeOf(ReferenceOf(BuildDebugImage({{.record = cut}}))), kErrorBadExeFormat);

  Bytes huge = RsdsRecord(kMockPdbGuid, kMockPdbAge, "mock.pdb");
  huge.resize(kMaxCodeViewRecord + 1);
  EXPECT_EQ(CodeOf(ReferenceOf(BuildDebugImage({{.record = huge}}))), kErrorBadExeFormat);
}

TEST(DebugInfoTest, ParseHeadersReadsTheDebugDirectoryEntry) {
  testing::ImageOffsets offsets;
  Bytes image = testing::BuildImage(testing::MockImageSpec(), &offsets);
  const std::size_t entry =
      offsets.certificate_table + ((kDebugDirectoryEntry - testing::layout::kCertificateDirectory) *
                                   testing::layout::kDirectorySize);
  Put(image, entry, kMockDirectoryRva);
  Put(image, entry + 4, kMockDirectorySize);
  const Result<ImageHeaders> headers = ParseHeaders(image);
  ASSERT_TRUE(headers) << headers.error().ToString();
  EXPECT_EQ(headers->debug_directory.rva, kMockDirectoryRva);
  EXPECT_EQ(headers->debug_directory.size, kMockDirectorySize);
}

TEST(PdbInfoTest, ReadsTheInfoAndDbiAges) {
  const Result<PdbIdentity> identity =
      IdentityOf(BuildPdb({.info_age = kAgeInfo, .dbi_age = kAgeDbi}));
  ASSERT_TRUE(identity) << identity.error().ToString();
  EXPECT_EQ(identity->guid, kMockPdbGuid);
  EXPECT_EQ(identity->age, kAgeInfo);
  EXPECT_EQ(identity->dbi_age, std::optional(kAgeDbi));
}

TEST(PdbInfoTest, ReadsEveryBlockSize) {
  for (std::uint32_t size = l::kSeedBlockSize; size <= kMaxBlockSize; size *= 2) {
    const Bytes file = BuildPdb({.block_size = size});
    RecordingReader reader(file);
    const Result<PdbIdentity> identity = ReadPdbIdentity(file.size(), reader.Reader());
    ASSERT_TRUE(identity) << size << ": " << identity.error().ToString();
    EXPECT_EQ(identity->age, kMockPdbAge);
    EXPECT_LT(reader.BytesRead(), kReadBound) << size << ": the PDB is not read whole";
  }
}

TEST(PdbInfoTest, AFileWithoutADbiStreamHasNoDbiAge) {
  const Result<PdbIdentity> identity = IdentityOf(BuildPdb({.dbi = false}));
  ASSERT_TRUE(identity) << identity.error().ToString();
  EXPECT_FALSE(identity->dbi_age);
}

TEST(PdbInfoTest, EveryTruncationIsRefused) {
  const Bytes whole = BuildPdb({});
  // The DBI stream's block is the last one.
  const std::size_t needed = (std::size_t{l::kDbiBlock} * l::kSeedBlockSize) + l::kDbiAge + 4;
  for (std::size_t size = 0; size < needed; ++size) {
    const Bytes cut(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));
    EXPECT_EQ(CodeOf(IdentityOf(cut)), kErrorInvalidData) << size;
  }
}

TEST(PdbInfoTest, RefusesEachMalformation) {
  const auto with = [](std::size_t offset, std::uint32_t value) {
    Bytes file = BuildPdb({});
    Put(file, offset, value);
    return CodeOf(IdentityOf(file));
  };
  constexpr std::size_t kDirectory = std::size_t{l::kDirectoryBlock} * l::kSeedBlockSize;
  constexpr std::uint32_t kMockMagic = 0x6B636F6D;  // "mock"
  EXPECT_EQ(with(0, kMockMagic), kErrorInvalidData);
  for (const std::uint32_t size :
       {0U, l::kSeedBlockSize / 2, l::kBadBlockSize, kMaxBlockSize * 2}) {
    EXPECT_EQ(with(l::kBlockSizeField, size), kErrorInvalidData) << size;
  }
  EXPECT_EQ(with(l::kBlockMapField, l::kBlockCount), kErrorInvalidData);
  EXPECT_EQ(with(l::kNumBlocksField, l::kDbiBlock), kErrorInvalidData) << "a block past the count";
  EXPECT_EQ(with(l::kDirectoryBytesField, 0), kErrorInvalidData);
  EXPECT_EQ(with(l::kDirectoryBytesField, kMaxPdbDirectoryBytes + 1), kErrorInvalidData);
  // One block map holds 128 directory blocks of 512 bytes.
  constexpr std::uint32_t kTwoBlockMaps = ((l::kSeedBlockSize / 4) + 1) * l::kSeedBlockSize;
  EXPECT_EQ(with(l::kDirectoryBytesField, kTwoBlockMaps), kErrorInvalidData) << "two block maps";
  EXPECT_EQ(with(kDirectory, 1), kErrorInvalidData) << "no info stream";
  EXPECT_EQ(with(kDirectory, kMaxPdbStreams + 1), kErrorInvalidData);
  // The directory: the count, four sizes, then the info and DBI block lists.
  constexpr std::size_t kInfoList = 20;
  constexpr std::size_t kDbiList = 24;
  EXPECT_EQ(with(kDirectory + l::kInfoSizeEntry, l::kShortInfoSize), kErrorInvalidData)
      << "a short info stream";
  EXPECT_EQ(with(kDirectory + l::kInfoSizeEntry, l::kNil), kErrorInvalidData)
      << "a nil info stream";
  EXPECT_EQ(with(kDirectory + kInfoList, l::kBlockCount), kErrorInvalidData) << "info block";
  EXPECT_EQ(with(kDirectory + kDbiList, l::kBlockCount + 1), kErrorInvalidData) << "DBI block";
}

TEST(PdbInfoTest, APdbIsForTheReferenceWithItsGuidAndEitherAge) {
  const PdbIdentity pdb{.guid = kMockPdbGuid, .age = kAgeInfo, .dbi_age = kAgeDbi};
  EXPECT_TRUE(IsPdbFor(pdb, {.guid = kMockPdbGuid, .age = kAgeInfo, .name = "mock.pdb"}));
  EXPECT_TRUE(IsPdbFor(pdb, {.guid = kMockPdbGuid, .age = kAgeDbi, .name = "mock.pdb"}));
  EXPECT_FALSE(IsPdbFor(pdb, {.guid = kMockPdbGuid, .age = kMockPdbAge, .name = "mock.pdb"}));
  PdbGuid other = kMockPdbGuid;
  other.back() = std::byte{0};
  EXPECT_FALSE(IsPdbFor(pdb, {.guid = other, .age = kAgeInfo, .name = "mock.pdb"}));
  EXPECT_FALSE(IsPdbFor({.guid = kMockPdbGuid, .age = kAgeInfo, .dbi_age = std::nullopt},
                        {.guid = kMockPdbGuid, .age = kAgeDbi, .name = "mock.pdb"}));
}

}  // namespace
}  // namespace qi::pe
