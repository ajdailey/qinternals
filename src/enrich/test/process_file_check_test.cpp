// ProcessFileCheck over fake files: the lock that binds an opened file to a process's image or
// mapping, its retry, and the comparison of the process's images with the file, as the process
// exits too.

#include "process_file_check.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>

#include "enricher_fakes.h"
#include "image_compare.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/native/process_image.h"

namespace qi::enrich::detail {
namespace {

using test::FakeFiles;

constexpr const wchar_t* kPath = LR"(C:\mock\a.exe)";
constexpr const wchar_t* kOther = LR"(C:\mock\b.exe)";
constexpr ProcessKey kProcess{.pid = 100, .create_time = 100};
constexpr std::uint32_t kErrorSharingViolation = 32;

class ProcessFileCheckTest : public ::testing::Test {
 protected:
  void SetUp() override {
    files_.Set(kPath, {.id = 1});
    files_.SetImage(kProcess, {kPath});
  }

  [[nodiscard]] FakeFiles& files() { return files_; }
  [[nodiscard]] const ProcessFileCheck& check() const { return check_; }
  [[nodiscard]] ProcessFileCheck::OpenedFile Opened() const {
    Result<ProcessFileCheck::OpenedFile> opened = check_.Open(kPath);
    EXPECT_TRUE(opened);
    return opened ? *std::move(opened) : ProcessFileCheck::OpenedFile{};
  }
  // NotItsFile for the image of kProcess, opened at kPath.
  [[nodiscard]] std::optional<Error> NotItsImage() const {
    return check_.NotItsFile({.process = kProcess}, kPath, Opened());
  }

 private:
  FakeFiles files_;
  ProcessFileCheck check_{files_};
};

// A sharing violation, which a scanner's handle can cause, is tried once more; another error is
// not.
TEST_F(ProcessFileCheckTest, TheLockIsTriedOnceMoreAfterASharingViolation) {
  files().Set(kPath, {.id = 1, .locked_out = 1});
  int held = 0;
  const auto count = [&held](const FileSource::LockedFile& /*file*/) { ++held; };
  EXPECT_TRUE(WhileLockedRetried(files(), kPath, count));
  EXPECT_EQ(files().counts().locked, 2);
  files().Set(kPath, {.id = 1, .locked_out = 2});
  const Result<void> refused = WhileLockedRetried(files(), kPath, count);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), kErrorSharingViolation);
  EXPECT_EQ(files().counts().locked, 4);
  EXPECT_FALSE(WhileLockedRetried(files(), LR"(C:\mock\missing.exe)", count));
  EXPECT_EQ(files().counts().locked, 5) << "not found: no second try";
  EXPECT_EQ(held, 1);
}

// The opened file is the process's while the locked file is that file, by identity and by name,
// and the process still names the path.
TEST_F(ProcessFileCheckTest, TheOpenedFileIsBoundByIdentityNameAndPath) {
  EXPECT_EQ(NotItsImage(), std::nullopt);

  files().ReplaceAfterOpen(kPath, {.id = 2});
  EXPECT_NE(NotItsImage(), std::nullopt) << "another file at the path when locked";

  auto name = std::make_shared<std::wstring>(LR"(\mock\a.exe)");
  files().Set(kPath, {.id = 1, .name = LR"(\mock\a.exe)", .live_name = name});
  const ProcessFileCheck::OpenedFile opened = Opened();
  *name = LR"(\mock\moved.exe)";
  EXPECT_NE(check().NotItsFile({.process = kProcess}, kPath, opened), std::nullopt)
      << "the opened file renamed: on FAT another file can take its identity";

  files().Set(kPath, {.id = 1});
  files().SetImage(kProcess, {kOther});
  EXPECT_NE(NotItsImage(), std::nullopt) << "the process names another path now";

  files().SetImage(kProcess, {kPath});
  files().Set(kPath, {.id = 1, .locked_out = 2});
  EXPECT_NE(NotItsImage(), std::nullopt) << "never locked";
  files().Set(kPath, {.id = 1, .locked_out = 1});
  EXPECT_EQ(NotItsImage(), std::nullopt) << "locked at the second try";
}

// A mapping of the file decides by itself; the base the PEB names, which the process writes, only
// when it can be compared.
TEST_F(ProcessFileCheckTest, AMappingThatCannotBeComparedKeepsTheReason) {
  const ProcessFileCheck::OpenedFile opened = Opened();
  const auto compare = [&] { return check().CompareImages(opened, kProcess, kPath, {}); };
  ProcessFileCheck::ImageFinding found = compare();
  EXPECT_EQ(found.differs, std::nullopt);
  EXPECT_TRUE(found.reason.empty());

  files().SetImageUncompared(kProcess);
  found = compare();
  EXPECT_EQ(found.differs, std::nullopt) << "a mapping of the file is there";
  EXPECT_TRUE(found.reason.contains(L"mock memory")) << found.reason;

  constexpr ProcessKey kUnmapped{.pid = 200, .create_time = 200};
  files().SetImageUnmapped(kUnmapped);
  EXPECT_EQ(check().CompareImages(opened, kUnmapped, kPath, {}).differs, L"no mapping of the file");

  constexpr ProcessKey kPatched{.pid = 300, .create_time = 300};
  files().SetImagePatched(kPatched);
  EXPECT_EQ(check().CompareImages(opened, kPatched, kPath, {}).differs, L"mock patch");

  constexpr ProcessKey kDenied{.pid = 400, .create_time = 400};
  constexpr std::uint32_t kErrorAccessDenied = 5;
  files().SetImageUnreadable(kDenied, Error::Win32(kErrorAccessDenied, L"mock OpenProcess"));
  found = check().CompareImages(opened, kDenied, kPath, {});
  EXPECT_EQ(found.differs, std::nullopt);
  EXPECT_TRUE(found.reason.contains(L"mock OpenProcess")) << found.reason;
}

// What the comparison keeps of the file is freed at each of its ends, before the signature check.
TEST_F(ProcessFileCheckTest, EveryEndOfTheComparisonFreesWhatItKeeps) {
  constexpr ProcessKey kPatched{.pid = 300, .create_time = 300};
  constexpr ProcessKey kDenied{.pid = 400, .create_time = 400};
  constexpr std::uint32_t kErrorAccessDenied = 5;
  files().SetImagePatched(kPatched);
  files().SetImageUnreadable(kDenied, Error::Win32(kErrorAccessDenied, L"mock OpenProcess"));
  const ProcessFileCheck::OpenedFile opened = Opened();
  int ended = 0;
  for (const ProcessKey& process : {kProcess, kPatched, kDenied}) {
    static_cast<void>(check().CompareImages(opened, process, kPath, {}));
    EXPECT_EQ(files().counts().images_ended, ++ended) << process.pid;
  }
  std::stop_source stop;
  stop.request_stop();
  static_cast<void>(check().CompareImages(opened, kProcess, kPath, stop.get_token()));
  EXPECT_EQ(files().counts().images_ended, ++ended) << "canceled";

  files().Set(kPath,
              {.id = 1,
               .compare = [](const ImageMemory& /*memory*/) -> Result<std::optional<std::wstring>> {
                 throw std::runtime_error("mock comparison");
               }});
  EXPECT_THROW(static_cast<void>(check().CompareImages(Opened(), kProcess, kPath, {})),
               std::runtime_error);
  EXPECT_EQ(files().counts().images_ended, ++ended) << "an exception";
}

// No mapping is compared once the check is stopped.
TEST_F(ProcessFileCheckTest, AStopEndsTheComparisonBetweenTwoMappings) {
  std::stop_source stop;
  int compared = 0;
  files().Set(kPath, {.id = 1, .compare = [&](const ImageMemory& /*memory*/) {
                        ++compared;
                        stop.request_stop();
                        return std::optional<std::wstring>();
                      }});
  files().SetImages(kProcess, {{.base = 0, .read = {}}, {.base = 1, .read = {}}});
  const ProcessFileCheck::ImageFinding found =
      check().CompareImages(Opened(), kProcess, kPath, stop.get_token());
  EXPECT_EQ(compared, 1);
  EXPECT_EQ(found.differs, std::nullopt);
  EXPECT_TRUE(found.reason.contains(L"canceled")) << found.reason;
}

// A mapping unmapped before its read is not compared: alone it leaves no mapping of the file, and
// beside one that matches it is the reason.
TEST_F(ProcessFileCheckTest, AnUnmappedMappingIsNotCompared) {
  const ProcessFileCheck::OpenedFile opened = Opened();
  files().SetImages(kProcess, {{.base = test::kUnmappedImage, .read = {}}});
  EXPECT_EQ(check().CompareImages(opened, kProcess, kPath, {}).differs, L"no mapping of the file");
  files().SetImages(kProcess,
                    {{.base = test::kUnmappedImage, .read = {}}, {.base = 0, .read = {}}});
  const ProcessFileCheck::ImageFinding found = check().CompareImages(opened, kProcess, kPath, {});
  EXPECT_EQ(found.differs, std::nullopt);
  EXPECT_TRUE(found.reason.contains(L"mock unmapped")) << found.reason;
}

// A read given up says nothing about the image, at the base the PEB names or of that base itself; a
// difference found in another image still decides.
TEST_F(ProcessFileCheckTest, AReadGivenUpIsNoDifference) {
  constexpr std::uint32_t kErrorTimeout = 1460;
  constexpr std::uint64_t kSlowImage = 0x50000;
  const Error given_up = Error::Win32(kErrorTimeout, L"mock read: it did not return");
  files().Set(
      kPath,
      {.id = 1, .compare = [&](const ImageMemory& memory) -> Result<std::optional<std::wstring>> {
         if (memory.base == kSlowImage) {
           return std::unexpected(given_up);
         }
         return std::optional<std::wstring>(L"mock patch");
       }});
  const ProcessFileCheck::OpenedFile opened = Opened();
  const ImageMemory slow{.base = kSlowImage, .read = {}, .mapped = false};
  const ImageMemory unknown{.read = {}, .mapped = false, .not_read = given_up};
  for (const ImageMemory& image : {slow, unknown}) {
    files().SetImages(kProcess, {image});
    const ProcessFileCheck::ImageFinding found = check().CompareImages(opened, kProcess, kPath, {});
    EXPECT_EQ(found.differs, std::nullopt);
    EXPECT_TRUE(found.reason.contains(L"it did not return")) << found.reason;
    files().SetImages(kProcess, {image, {.base = 1, .read = {}}});
    EXPECT_EQ(check().CompareImages(opened, kProcess, kPath, {}).differs, L"mock patch");
  }
}

// Mappings left out are never a match: matching ones give a verdict of their own in place of one
// that trusts the file, any other verdict stays, and a difference in one compared decides.
TEST_F(ProcessFileCheckTest, MappingsLeftOutAreNotVerified) {
  constexpr std::uint32_t kErrorNotEnoughQuota = 1816;
  const ProcessFileCheck::OpenedFile opened = Opened();
  const ImageMemory left_out{.read = {},
                             .not_read = Error::Win32(kErrorNotEnoughQuota, L"mock: not all"),
                             .left_out = true};
  files().SetImages(kProcess, {{.base = 0, .read = {}}, left_out});
  const ProcessFileCheck::ImageFinding found = check().CompareImages(opened, kProcess, kPath, {});
  EXPECT_EQ(found.differs, std::nullopt);
  EXPECT_EQ(found.reason, L"") << "every mapping compared matched";
  const auto give = [](const ProcessFileCheck::ImageFinding& finding, Verdict verdict) {
    Signature signature;
    ProcessFileCheck::WithFinding(
        [&signature](const FileFactsResult& result) {
          signature = result ? test::SignatureIn(**result) : Signature{};
        },
        finding)(
        std::make_shared<const FileFacts>(FileFacts{.signature = Signature{.verdict = verdict}}));
    return signature;
  };
  const auto given = [&](Verdict verdict) { return give(found, verdict); };
  EXPECT_EQ(given(Verdict::kVerified).verdict, Verdict::kPartlyCompared);
  EXPECT_EQ(given(Verdict::kVerified).image, L"") << "the verdict says it";
  EXPECT_TRUE(given(Verdict::kVerified).revocation_known);
  EXPECT_EQ(given(Verdict::kRevocationUnknown).verdict, Verdict::kPartlyCompared);
  EXPECT_FALSE(given(Verdict::kRevocationUnknown).revocation_known);
  EXPECT_EQ(given(Verdict::kUnsigned).verdict, Verdict::kUnsigned);
  EXPECT_TRUE(given(Verdict::kUnsigned).image.contains(L"mock: not all"));

  // One of the mappings that are compared fails: its error stands beside the verdict.
  files().SetImages(kProcess, {{.base = test::kUncomparedImage, .read = {}}, left_out});
  const Signature failed =
      give(check().CompareImages(opened, kProcess, kPath, {}), Verdict::kVerified);
  EXPECT_EQ(failed.verdict, Verdict::kPartlyCompared);
  EXPECT_FALSE(failed.image.empty());
  EXPECT_FALSE(failed.image.contains(L"mock: not all")) << failed.image;

  files().SetImages(kProcess, {{.base = test::kPatchedImage, .read = {}}, left_out});
  EXPECT_EQ(check().CompareImages(opened, kProcess, kPath, {}).differs, L"mock patch");
}

// A process's mappings vanish when it exits. Asked after the walk, an ending process is not read; a
// live one that unmapped its image runs no image of its file.
TEST_F(ProcessFileCheckTest, MappingsGoneFromAnEndingProcessAreNotADifference) {
  const ProcessFileCheck::OpenedFile opened = Opened();
  const auto vanished = [&](bool ending) {
    files().SetImages(
        kProcess, {{.base = test::kUnmappedImage, .read = {}, .mapped = true, .exited = [ending] {
                      return ending;
                    }}});
    return check().CompareImages(opened, kProcess, kPath, {});
  };
  const ProcessFileCheck::ImageFinding ending = vanished(true);
  EXPECT_EQ(ending.differs, std::nullopt);
  EXPECT_TRUE(ending.reason.contains(L"not read, the process has exited")) << ending.reason;
  EXPECT_EQ(vanished(false).differs, L"no mapping of the file");
}

// A region query fails once the address space is gone, which can be after the exit check made
// before the query: asked again, an ending process is not read; a live one keeps the query's error.
TEST_F(ProcessFileCheckTest, ARegionQueryFailingAsTheProcessEndsIsNotRead) {
  constexpr std::uint64_t kImageBase = 0x40000;
  constexpr std::uint32_t kErrorAccessDenied = 5;
  files().Set(kPath, {.id = 1, .compare = [](const ImageMemory& memory) {
                        return DescribeDifference(
                            std::optional(
                                ImageDifference{.rva = 0, .part = L"headers", .unreadable = true}),
                            memory);
                      }});
  const ProcessFileCheck::OpenedFile opened = Opened();
  const auto queried = [&](bool ends) {
    auto asked = std::make_shared<int>(0);
    files().SetImages(
        kProcess,
        {{.base = kImageBase,
          .read = {},
          .mapped = true,
          // Live at the first question, before the query; `ends` from the second.
          .exited = [asked, ends] { return ends && ++*asked > 1; },
          .region = [](std::uint32_t /*rva*/) -> Result<native::MemoryRegion> {
            return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock VirtualQueryEx"));
          }}});
    return check().CompareImages(opened, kProcess, kPath, {});
  };
  const ProcessFileCheck::ImageFinding ending = queried(true);
  EXPECT_EQ(ending.differs, std::nullopt);
  EXPECT_TRUE(ending.reason.contains(L"headers at RVA 0x0: not read, the process has exited"))
      << ending.reason;
  const ProcessFileCheck::ImageFinding live = queried(false);
  EXPECT_EQ(live.differs, std::nullopt);
  EXPECT_TRUE(live.reason.contains(L"mock VirtualQueryEx")) << live.reason;
}

TEST_F(ProcessFileCheckTest, AFindingReplacesTheVerdictOrAddsTheReason) {
  const auto with = [](ProcessFileCheck::ImageFinding finding) {
    Signature given;
    FileFacts facts;
    facts.signature = Signature{.verdict = Verdict::kVerified, .signer = L"Mock Signer"};
    ProcessFileCheck::WithFinding(
        [&given](const FileFactsResult& result) { given = test::SignatureIn(**result); },
        std::move(finding))(std::make_shared<const FileFacts>(facts));
    return given;
  };
  const Signature differs = with({.differs = L"mock patch", .reason = {}});
  EXPECT_EQ(differs.verdict, Verdict::kImageDiffers);
  EXPECT_EQ(differs.image, L"mock patch");
  EXPECT_TRUE(differs.signer.empty());
  const Signature reason = with({.differs = std::nullopt, .reason = L"mock denied"});
  EXPECT_EQ(reason.verdict, Verdict::kVerified);
  EXPECT_EQ(reason.image, L"mock denied");
}

}  // namespace
}  // namespace qi::enrich::detail
