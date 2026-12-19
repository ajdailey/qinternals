// The Enricher's checks of a process image and of a module at its base (ProcessFileCheck): the file
// the process names, the lock against rename, and the image compared with its file.

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "enricher_fakes.h"
#include "enricher_fixture.h"
#include "image_compare.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/native/process_image.h"
#include "qi/workers/workers.h"

namespace qi::enrich {
namespace {

using test::Answer;
using test::EnricherTest;
using test::kBase;
using test::kMapped;
using test::kPath;
using test::WaitUntil;
using workers::Priority;

// A process can rename its image and put another file in its place. The check opens the file at the
// path the process names; then, with that file locked against rename, the locked file must be the
// opened one and the process must still name the path. A swap between any two steps gives kChanged.
TEST_F(EnricherTest, AProcessIsCheckedByTheImageItRunsNow) {
  constexpr const wchar_t* kMoved = LR"(C:\mock\moved.exe)";
  files().Set(kPath, {.id = 1});
  files().Set(kMoved, {.id = 2});
  const auto check = [this](std::uint32_t pid) {
    return Check({.file = {.process = ProcessKey{.pid = pid, .create_time = pid}},
                  .signature = true,
                  .priority = Priority::kNormal});
  };
  constexpr std::uint32_t kNow = 100;
  files().SetImage({.pid = kNow, .create_time = kNow}, {kMoved});
  Answer answer;
  static_cast<void>(enricher().Request(
      {.file = {.path = kPath, .process = ProcessKey{.pid = kNow, .create_time = kNow}},
       .signature = true,
       .priority = Priority::kNormal},
      answer.Done()));
  const std::shared_ptr<const FileFacts> facts = answer.Wait();
  ASSERT_NE(facts, nullptr);
  EXPECT_EQ(test::SignatureIn(*facts).verdict, Verdict::kVerified);
  ASSERT_TRUE(facts->file && *facts->file);
  EXPECT_EQ((*facts->file)->last_write, 2U) << "the file at its path now, not the snapshot's";
  EXPECT_EQ(files().opened().front(), kMoved);

  constexpr std::uint32_t kRenamed = 200;
  files().SetImage({.pid = kRenamed, .create_time = kRenamed}, {kPath, kMoved});
  EXPECT_EQ(check(kRenamed), Verdict::kChanged) << "another name under the lock";
  constexpr std::uint32_t kSwapped = 300;
  files().SetImage({.pid = kSwapped, .create_time = kSwapped}, {kPath});
  files().ReplaceAfterOpen(kPath, {.id = 4});
  EXPECT_EQ(check(kSwapped), Verdict::kChanged) << "another file at the path under the lock";
  constexpr std::uint32_t kLater = 400;
  files().Set(kPath, {.id = 1});
  files().SetImage({.pid = kLater, .create_time = kLater}, {kPath, kPath, kMoved});
  EXPECT_EQ(check(kLater), Verdict::kVerified) << "a rename after the lock changes nothing";
  constexpr std::uint32_t kGone = 500;
  EXPECT_EQ(check(kGone), Verdict::kUnreadable);
}

// A handle that may write or delete the file keeps the lock out: one more try, then kChanged.
TEST_F(EnricherTest, ALockedOutCheckTriesOnceMore) {
  constexpr std::uint32_t kOnce = 100;
  constexpr std::uint32_t kTwice = 200;
  constexpr const wchar_t* kOther = LR"(C:\mock\other.exe)";
  files().Set(kPath, {.id = 1, .locked_out = 1});
  files().Set(kOther, {.id = 2, .locked_out = 2});
  files().SetImage({.pid = kOnce, .create_time = kOnce}, {kPath});
  files().SetImage({.pid = kTwice, .create_time = kTwice}, {kOther});
  for (const auto& [pid, verdict] :
       {std::pair(kOnce, Verdict::kVerified), std::pair(kTwice, Verdict::kChanged)}) {
    EXPECT_EQ(Check({.file = {.process = ProcessKey{.pid = pid, .create_time = pid}},
                     .signature = true,
                     .priority = Priority::kNormal}),
              verdict)
        << pid;
  }
}

// FAT names a file by the place of its directory entry: two files can have one identity. The lock
// also compares their names on the volume, the opened file's read under the lock: a copy at the
// path when opened, renamed away before the image came back, is not the image.
TEST_F(EnricherTest, TwoFilesOfOneIdentityAreToldApartByName) {
  constexpr std::uint32_t kPid = 100;
  const auto opened_name = std::make_shared<std::wstring>(kPath);
  files().Set(kPath, {.id = 1, .live_name = opened_name});
  files().SetImage({.pid = kPid, .create_time = kPid}, {kPath});
  // After the open, the image is at the path again, with the copy's identity; the copy, renamed
  // away, has another name by the time the lock is taken.
  files().ReplaceAfterOpen(
      kPath, {.id = 1, .on_lock = [opened_name] { *opened_name = LR"(C:\mock\q.tmp)"; }});
  EXPECT_EQ(Check({.file = {.process = ProcessKey{.pid = kPid, .create_time = kPid}},
                   .signature = true,
                   .priority = Priority::kNormal}),
            Verdict::kChanged);
}

// Two processes of one program checked at once: one signature check of the file, joined, and the
// image compared for each process.
TEST_F(EnricherTest, AnImageCheckJoinsTheFilesCheckAndComparesItsOwnImage) {
  constexpr std::uint32_t kClean = 100;
  constexpr std::uint32_t kPatched = 200;
  const auto held = std::make_shared<std::binary_semaphore>(0);
  files().Set(kPath, {.id = 1, .held = held});
  files().SetImage({.pid = kClean, .create_time = kClean}, {kPath});
  files().SetImage({.pid = kPatched, .create_time = kPatched}, {kPath});
  files().SetImagePatched({.pid = kPatched, .create_time = kPatched});
  Answer clean;
  Answer patched;
  static_cast<void>(
      enricher().Request({.file = {.process = ProcessKey{.pid = kClean, .create_time = kClean}},
                          .signature = true,
                          .priority = Priority::kNormal},
                         clean.Done()));
  ASSERT_TRUE(WaitUntil([this] { return files().counts().entered == 1; }));
  static_cast<void>(
      enricher().Request({.file = {.process = ProcessKey{.pid = kPatched, .create_time = kPatched}},
                          .signature = true,
                          .priority = Priority::kNormal},
                         patched.Done()));
  ASSERT_TRUE(WaitUntil([this] { return files().counts().images_compared == 2; }));
  held->release();
  ASSERT_NE(clean.Wait(), nullptr);
  ASSERT_NE(patched.Wait(), nullptr);
  EXPECT_EQ(test::SignatureIn(*clean.Wait()).verdict, Verdict::kVerified);
  EXPECT_EQ(test::SignatureIn(*patched.Wait()).verdict, Verdict::kImageDiffers);
  EXPECT_EQ(files().counts().entered, 1) << "one signature check";
}

// A mapped data file changes under any check: its name at the base alone is compared, with no lock,
// so its owner's writes are never refused.
TEST_F(EnricherTest, AMappedDataFileTakesNoLock) {
  constexpr std::uint32_t kPid = 100;
  files().Set(kMapped, {.id = 1, .locked_out = 2});
  files().SetMapped({.pid = kPid, .create_time = kPid}, kBase, {kMapped});
  EXPECT_EQ(Check({.file = {.path = kMapped,
                            .process = ProcessKey{.pid = kPid, .create_time = kPid},
                            .base = kBase,
                            .data = true},
                   .signature = true,
                   .priority = Priority::kNormal}),
            Verdict::kVerified);
  EXPECT_EQ(files().counts().locked, 0);
}

// A lazy check reads in background mode, but takes the lock in normal mode: others wait on it.
TEST_F(EnricherTest, TheLockIsTakenInNormalMode) {
  constexpr std::uint32_t kPid = 100;
  files().Set(kPath, {.id = 1});
  files().SetImage({.pid = kPid, .create_time = kPid}, {kPath});
  EXPECT_EQ(Check({.file = {.process = ProcessKey{.pid = kPid, .create_time = kPid}},
                   .signature = true,
                   .priority = Priority::kLazy}),
            Verdict::kVerified);
  EXPECT_EQ(files().counts().locked, 1);
  EXPECT_EQ(files().counts().locked_in_background, 0);
}

// The image of a process is compared with its file: a difference is a verdict of its own, above
// the signature's; an image that cannot be read says why beside the verdict. Never kept for
// another process of the same file.
TEST_F(EnricherTest, AProcessImageThatDiffersFromItsFileIsNotVerified) {
  constexpr std::uint32_t kPatched = 100;
  constexpr std::uint32_t kDenied = 200;
  constexpr std::uint32_t kClean = 300;
  constexpr std::uint32_t kErrorAccessDenied = 5;
  constexpr const wchar_t* kOther = LR"(C:\mock\other.exe)";
  files().Set(kPath, {.id = 1, .image_differs = L".text at RVA 0x1050"});
  files().Set(kOther, {.id = 2});
  files().SetImage({.pid = kPatched, .create_time = kPatched}, {kPath});
  files().SetImage({.pid = kDenied, .create_time = kDenied}, {kOther});
  files().SetImage({.pid = kClean, .create_time = kClean}, {kOther});
  files().SetImageUnreadable({.pid = kDenied, .create_time = kDenied},
                             Error::Win32(kErrorAccessDenied, L"mock OpenProcess"));
  const auto signature = [this](std::uint32_t pid) {
    Answer answer;
    static_cast<void>(
        enricher().Request({.file = {.process = ProcessKey{.pid = pid, .create_time = pid}},
                            .signature = true,
                            .priority = Priority::kNormal},
                           answer.Done()));
    const std::shared_ptr<const FileFacts> facts = answer.Wait();
    return facts ? test::SignatureIn(*facts) : Signature{};
  };
  constexpr std::uint32_t kMainImage = 500;
  files().SetMapped({.pid = kMainImage, .create_time = kMainImage}, kBase, {kMapped});
  files().Set(kMapped, {.id = 3});
  files().SetImagePatched({.pid = kMainImage, .create_time = kMainImage});
  Answer module;
  static_cast<void>(enricher().Request(
      {.file = {.path = kMapped,
                .process = ProcessKey{.pid = kMainImage, .create_time = kMainImage},
                .base = kBase,
                .main_image = true},
       .signature = true,
       .priority = Priority::kNormal},
      module.Done()));
  ASSERT_NE(module.Wait(), nullptr);
  EXPECT_EQ(test::SignatureIn(*module.Wait()).verdict, Verdict::kImageDiffers)
      << "a module row of the main image, as qi modules -s gives it";
  const Signature patched = signature(kPatched);
  EXPECT_EQ(patched.verdict, Verdict::kImageDiffers);
  EXPECT_EQ(patched.image, L".text at RVA 0x1050");
  EXPECT_TRUE(patched.signer.empty());
  const Signature denied = signature(kDenied);
  EXPECT_EQ(denied.verdict, Verdict::kVerified);
  EXPECT_TRUE(denied.image.contains(L"mock OpenProcess")) << denied.image;
  EXPECT_TRUE(signature(kClean).image.empty()) << "the same file, another process: compared anew";
  constexpr std::uint32_t kPatchedLater = 400;
  files().SetImage({.pid = kPatchedLater, .create_time = kPatchedLater}, {kOther});
  files().SetImagePatched({.pid = kPatchedLater, .create_time = kPatchedLater});
  EXPECT_EQ(signature(kPatchedLater).verdict, Verdict::kImageDiffers)
      << "the file's verdict is kept, the image's is not";
  constexpr std::uint32_t kUnmapped = 600;
  files().SetImage({.pid = kUnmapped, .create_time = kUnmapped}, {kOther});
  files().SetImageUnmapped({.pid = kUnmapped, .create_time = kUnmapped});
  const Signature unmapped = signature(kUnmapped);
  EXPECT_EQ(unmapped.verdict, Verdict::kImageDiffers);
  EXPECT_EQ(unmapped.image, L"no mapping of the file")
      << "no region maps the file and the PEB's base cannot be read";
}

// No other process can read a secure (IUM) process's memory: its image is not compared, and no read
// is made. When the flag cannot be read, the image is compared, and headers that cannot be read in
// a mapping of the file still differ.
TEST_F(EnricherTest, ASecureProcessImageIsNotCompared) {
  constexpr ProcessKey kSecure{.pid = 100, .create_time = 100};
  constexpr ProcessKey kUnknown{.pid = 200, .create_time = 200};
  constexpr std::uint64_t kImageBase = 0x40000;
  constexpr std::uint32_t kPageReadOnly = 2;
  constexpr std::uint32_t kErrorAccessDenied = 5;
  files().Set(kPath, {.id = 1, .compare = [](const ImageMemory& memory) {
                        return detail::DescribeDifference(
                            std::optional(detail::ImageDifference{
                                .rva = 0, .part = L"headers", .unreadable = true}),
                            memory);
                      }});
  const ImageMemory unreadable{.base = kImageBase,
                               .read = {},
                               .region = [](std::uint32_t /*rva*/) -> Result<native::MemoryRegion> {
                                 return native::MemoryRegion{.allocation_base = kImageBase,
                                                             .image = true,
                                                             .protection = kPageReadOnly};
                               }};
  for (const ProcessKey& process : {kSecure, kUnknown}) {
    files().SetImage(process, {kPath});
    files().SetImages(process, {unreadable});
  }
  files().SetSecure(kSecure, true);
  files().SetSecure(kUnknown, std::unexpected(Error::Win32(kErrorAccessDenied, L"mock query")));
  const auto signature = [this](const ProcessKey& process) {
    Answer answer;
    static_cast<void>(enricher().Request(
        {.file = {.process = process}, .signature = true, .priority = Priority::kNormal},
        answer.Done()));
    const std::shared_ptr<const FileFacts> facts = answer.Wait();
    return facts ? test::SignatureIn(*facts) : Signature{};
  };
  const Signature secure = signature(kSecure);
  EXPECT_EQ(secure.verdict, Verdict::kVerified);
  EXPECT_EQ(secure.image, L"secure process");
  EXPECT_EQ(files().counts().images_compared, 0) << "no read of a secure process";
  const Signature unknown = signature(kUnknown);
  EXPECT_EQ(unknown.verdict, Verdict::kImageDiffers);
  EXPECT_EQ(unknown.image, L"headers at RVA 0x0 cannot be read (protection 0x2)");
  EXPECT_EQ(files().counts().images_compared, 1);
}

// A module's file is the one mapped at its base, under the same lock; a base that maps another file
// than the row's gives kChanged.
TEST_F(EnricherTest, AModuleIsCheckedByTheFileMappedAtItsBase) {
  constexpr const wchar_t* kOther = LR"(\\?\GLOBALROOT\Device\MockVolume\other.dll)";
  files().Set(kMapped, {.id = 1});
  files().Set(kOther, {.id = 2});
  const auto check = [this](std::uint32_t pid) {
    return Check({.file = {.path = kMapped,
                           .process = ProcessKey{.pid = pid, .create_time = pid},
                           .base = kBase},
                  .signature = true,
                  .priority = Priority::kNormal});
  };
  constexpr std::uint32_t kSame = 100;
  files().SetMapped({.pid = kSame, .create_time = kSame}, kBase, {kMapped});
  EXPECT_EQ(check(kSame), Verdict::kVerified);
  constexpr std::uint32_t kRemapped = 200;
  files().SetMapped({.pid = kRemapped, .create_time = kRemapped}, kBase, {kOther});
  EXPECT_EQ(check(kRemapped), Verdict::kChanged) << "another file mapped at the base";
  constexpr std::uint32_t kRenamed = 300;
  files().SetMapped({.pid = kRenamed, .create_time = kRenamed}, kBase, {kMapped, kOther});
  EXPECT_EQ(check(kRenamed), Verdict::kChanged) << "renamed before the lock";
}

}  // namespace
}  // namespace qi::enrich
