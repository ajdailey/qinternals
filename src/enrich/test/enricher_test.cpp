// The Enricher on Workers over fake files: which requests share a check or a kept answer, the
// limits, and the files that are not checked. Its checks of a process image are in
// enricher_process_test.cpp, its shutdown in enricher_shutdown_test.cpp.

#include "qi/enrich/enricher.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <string>

#include "enricher_fakes.h"
#include "enricher_fixture.h"
#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/remote_spellings.h"
#include "qi/workers/workers.h"

namespace qi::enrich {
namespace {

using native::RevocationMode;
using test::Answer;
using test::EnricherTest;
using test::FakeFiles;
using test::kPath;
using test::SignatureOf;
using test::WaitUntil;
using workers::Priority;

TEST_F(EnricherTest, OneOpenGivesBothFactsAndTheAnswerIsKept) {
  files().Set(kPath, {.id = 1});
  FileRequest both = SignatureOf(kPath);
  both.version = true;
  Answer answer;
  static_cast<void>(enricher().Request(both, answer.Done()));
  const std::shared_ptr<const FileFacts> facts = answer.Wait();
  ASSERT_NE(facts, nullptr);
  EXPECT_EQ(test::SignatureIn(*facts).verdict, Verdict::kVerified);
  EXPECT_EQ(test::SignatureIn(*facts).signer, L"Mock Signer");
  EXPECT_EQ(test::VersionIn(*facts).company, L"Mock Company");
  EXPECT_EQ(files().counts().opened, 1);
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kVerified);
  EXPECT_EQ(files().counts().checked, 1) << "the second answer is the kept one";
}

TEST_F(EnricherTest, ThePackerSignIsReadAloneAndKept) {
  files().Set(kPath, {.id = 1, .packed = PackedSign{.section = L"UPX0"}});
  FileRequest request;
  request.file.path = kPath;
  request.packed = true;
  for (int i = 0; i < 2; ++i) {
    Answer answer;
    static_cast<void>(enricher().Request(request, answer.Done()));
    const std::shared_ptr<const FileFacts> facts = answer.Wait();
    ASSERT_NE(facts, nullptr);
    ASSERT_TRUE(facts->packed && *facts->packed);
    EXPECT_EQ(**facts->packed, PackedSign{.section = L"UPX0"});
    EXPECT_FALSE(facts->signature || facts->version);
  }
  EXPECT_EQ(files().counts().checked, 0) << "no signature check";
}

TEST_F(EnricherTest, AReplacedFileIsCheckedAgain) {
  files().Set(kPath, {.id = 1});
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kVerified);
  native::SignatureFacts changed = test::GoodFacts();
  changed.code = native::kTrustBadDigest;
  files().Set(kPath, {.id = 2, .cache_only = changed});
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kNotTrusted);
}

// While one check is held, a request for its path and one for another name of the file wait for its
// answer.
TEST_F(EnricherTest, RequestsForOneFileShareOneCheck) {
  constexpr const wchar_t* kOtherName = LR"(C:\mock\link.dll)";
  const auto held = std::make_shared<std::binary_semaphore>(0);
  files().Set(kPath, {.id = 1, .held = held});
  files().Set(kOtherName, {.id = 1});
  std::array<Answer, 3> answers;
  static_cast<void>(enricher().Request(SignatureOf(kPath), answers.at(0).Done()));
  ASSERT_TRUE(WaitUntil([this] { return files().counts().entered == 1; }));
  static_cast<void>(enricher().Request(SignatureOf(kPath), answers.at(1).Done()));
  static_cast<void>(enricher().Request(SignatureOf(kOtherName), answers.at(2).Done()));
  ASSERT_TRUE(WaitUntil([this] { return files().counts().opened == 3; }));
  held->release();
  for (Answer& answer : answers) {
    EXPECT_EQ(answer.WaitVerdict(), Verdict::kVerified);
  }
  EXPECT_EQ(files().counts().checked, 1);
}

// A lazy check can be held up without end at background priority, so the user's request reads the
// file again.
TEST_F(EnricherTest, ANormalRequestDoesNotWaitForALazyCheck) {
  constexpr const wchar_t* kOtherName = LR"(C:\mock\link.dll)";
  const auto held = std::make_shared<std::binary_semaphore>(0);
  files().Set(kPath, {.id = 1, .held = held});
  files().Set(kOtherName, {.id = 1});
  Answer lazy;
  static_cast<void>(enricher().Request(
      SignatureOf(kPath, RevocationMode::kCacheOnly, Priority::kLazy), lazy.Done()));
  ASSERT_TRUE(WaitUntil([this] { return files().counts().entered == 1; }));
  Answer asked;
  static_cast<void>(enricher().Request(SignatureOf(kOtherName), asked.Done()));
  EXPECT_TRUE(WaitUntil([this] { return files().counts().checked == 1; }));
  EXPECT_EQ(asked.WaitVerdict(), Verdict::kVerified) << "while the lazy check is held";
  EXPECT_FALSE(lazy.gone());
  held->release();
  EXPECT_EQ(lazy.WaitVerdict(), Verdict::kVerified);
}

TEST_F(EnricherTest, ACacheOnlyVerdictAnswersNoOnlineRequest) {
  files().Set(kPath, {.id = 1, .cache_only = test::OfflineFacts()});
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kRevocationUnknown);
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kRevocationUnknown);
  EXPECT_EQ(files().counts().checked, 1) << "nothing on the network could change it";
  EXPECT_EQ(Check(SignatureOf(kPath, RevocationMode::kOnline)), Verdict::kVerified);
  EXPECT_EQ(files().counts().checked, 2);
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kVerified) << "the online verdict answers both";
  EXPECT_EQ(files().counts().checked, 2);
}

// Once the servers answer again, so does the next request.
TEST_F(EnricherTest, AFailureOfTheNetworkIsNotKept) {
  files().Set(kPath, {.id = 1, .online = test::OfflineFacts()});
  EXPECT_EQ(Check(SignatureOf(kPath, RevocationMode::kOnline)), Verdict::kRevocationUnknown);
  files().Set(kPath, {.id = 1});
  EXPECT_EQ(Check(SignatureOf(kPath, RevocationMode::kOnline)), Verdict::kVerified);
}

TEST_F(EnricherTest, AFileWrittenDuringItsCheckHasNoVerdict) {
  files().Set(kPath, {.id = 1, .written_meanwhile = true});
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kChanged);
  EXPECT_EQ(Check(SignatureOf(kPath)), Verdict::kChanged);
  EXPECT_EQ(files().counts().checked, 2) << "not kept";
}

TEST_F(EnricherTest, AFailureIsAnAnswer) {
  EXPECT_EQ(Check(SignatureOf(LR"(C:\mock\missing.dll)")), Verdict::kUnreadable);
  files().Set(kPath, {.id = 1, .throws = true});
  Answer answer;
  static_cast<void>(enricher().Request(SignatureOf(kPath), answer.Done()));
  const std::shared_ptr<const FileFacts> facts = answer.Wait();
  ASSERT_NE(facts, nullptr);
  EXPECT_EQ(test::SignatureIn(*facts).verdict, Verdict::kUnreadable);
  EXPECT_TRUE(test::SignatureIn(*facts).error.contains(L"mock check"));
}

TEST_F(EnricherTest, AFileOnAShareIsOpenedOnlyWhenAskedFor) {
  constexpr const wchar_t* kShared = LR"(\\mockserver\share\a.dll)";
  files().Set(kShared, {.id = 1});
  EXPECT_EQ(Check(SignatureOf(kShared, RevocationMode::kCacheOnly, Priority::kLazy)),
            Verdict::kNotChecked);
  EXPECT_EQ(files().counts().opened, 0);
  EXPECT_EQ(Check(SignatureOf(kShared)), Verdict::kVerified);
}

// A loader path is written by its process: a path that can lead to a server or a pipe is not
// opened, also when the user asks.
TEST_F(EnricherTest, AStatedPathIsOpenedOnALocalDriveAlone) {
  files().SetEveryOther({});
  for (const wchar_t* path : test_support::kRemoteSpellings) {
    EXPECT_EQ(Check({.file = {.path = path, .stated = true},
                     .signature = true,
                     .priority = Priority::kNormal}),
              Verdict::kNotChecked)
        << path;
  }
  EXPECT_TRUE(files().opened().empty());
}

// A request for no fact opens the file for its identity alone.
TEST_F(EnricherTest, ARequestForNoFactGivesTheFile) {
  constexpr std::uint64_t kId = 7;
  files().Set(kPath, {.id = kId});
  Answer answer;
  static_cast<void>(
      enricher().Request({.file = {.path = kPath}, .priority = Priority::kLazy}, answer.Done()));
  const std::shared_ptr<const FileFacts> facts = answer.Wait();
  ASSERT_NE(facts, nullptr);
  ASSERT_TRUE(facts->file && *facts->file);
  EXPECT_EQ((*facts->file)->last_write, kId);
  EXPECT_FALSE(facts->signature || facts->version || facts->packed);
  EXPECT_FALSE(facts->entry_place_ids);
  EXPECT_EQ(files().counts().checked, 0);
}

// A file whose file system cannot be read counts as on FAT: each request reads it, and its answer
// carries FileFacts::entry_place_ids.
TEST_F(EnricherTest, AFileOfAnUnknownFileSystemIsReadByEachRequest) {
  constexpr std::uint32_t kErrorAccessDenied = 5;
  files().Set(
      kPath,
      {.id = 1, .entry_place_ids = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock"))});
  for (int i = 0; i < 2; ++i) {
    Answer answer;
    static_cast<void>(enricher().Request(SignatureOf(kPath), answer.Done()));
    const std::shared_ptr<const FileFacts> facts = answer.Wait();
    ASSERT_NE(facts, nullptr);
    EXPECT_EQ(test::SignatureIn(*facts).verdict, Verdict::kVerified);
    EXPECT_TRUE(facts->entry_place_ids);
  }
  EXPECT_EQ(files().counts().checked, 2) << "neither answer from the cache";
}

// Lazy checks leave one thread to a request the user makes; a waiting request can be dropped.
TEST_F(EnricherTest, LazyChecksLeaveAThreadAndAWaitingOneCanBeDropped) {
  struct Held {
    std::shared_ptr<std::binary_semaphore> gate = std::make_shared<std::binary_semaphore>(0);
    Answer answer;
  };
  std::array<Held, Enricher::kMostLazySignatures> holding;
  constexpr std::uint64_t kFirstHeldId = 10;
  std::uint64_t id = kFirstHeldId;
  for (Held& held : holding) {
    const std::wstring path = std::format(LR"(C:\mock\held{}.dll)", id);
    files().Set(path, {.id = id++, .held = held.gate});
    static_cast<void>(enricher().Request(
        SignatureOf(path, RevocationMode::kCacheOnly, Priority::kLazy), held.answer.Done()));
  }
  constexpr int kHeld = static_cast<int>(Enricher::kMostLazySignatures);
  ASSERT_TRUE(WaitUntil([this] { return files().counts().entered == kHeld; }));
  files().Set(kPath, {.id = 1});
  Answer dropped;
  const std::uint64_t waiting = enricher().Request(
      SignatureOf(kPath, RevocationMode::kCacheOnly, Priority::kLazy), dropped.Done());
  constexpr const wchar_t* kAsked = LR"(C:\mock\asked.dll)";
  files().Set(kAsked, {.id = 2});
  EXPECT_EQ(Check(SignatureOf(kAsked)), Verdict::kVerified) << "while the lazy checks are held";
  Answer version;
  static_cast<void>(enricher().Request(
      {.file = {.path = kAsked}, .version = true, .priority = Priority::kLazy}, version.Done()));
  const std::shared_ptr<const FileFacts> read = version.Wait();
  ASSERT_NE(read, nullptr) << "a lazy read of the version finds a thread too";
  EXPECT_EQ(test::VersionIn(*read).company, L"Mock Company");
  EXPECT_FALSE(dropped.gone());
  enricher().Drop(waiting);
  EXPECT_TRUE(dropped.gone());
  EXPECT_EQ(dropped.Wait(), nullptr);
  for (Held& held : holding) {
    held.gate->release();
    EXPECT_EQ(held.answer.WaitVerdict(), Verdict::kVerified);
  }
  EXPECT_EQ(files().counts().opened, kHeld + 2) << "the dropped request opened nothing";
}

// Every read of a lazy check runs in background mode, and nothing after them: the I/O thread, the
// second to start, is started by the check's own thread, under a lock others wait for.
TEST(EnricherThreadTest, OnlyTheReadsOfALazyCheckRunInBackgroundMode) {
  test_support::RecordingLogSink log;
  std::atomic<int> starts{0};
  std::atomic<int> starts_in_background{0};
  workers::Workers workers({.before_thread_start =
                                [&starts, &starts_in_background] {
                                  ++starts;
                                  starts_in_background += test::InBackgroundMode() ? 1 : 0;
                                }},
                           log);
  const auto files = std::make_shared<FakeFiles>();
  files->Set(kPath, {.id = 1});
  Enricher enricher(workers, files);
  const auto check = [&enricher](Priority priority) {
    FileRequest request = SignatureOf(kPath, RevocationMode::kCacheOnly, priority);
    request.version = priority == Priority::kLazy;
    Answer answer;
    static_cast<void>(enricher.Request(request, answer.Done()));
    EXPECT_EQ(answer.WaitVerdict(), Verdict::kVerified);
  };
  check(Priority::kLazy);
  constexpr int kLazyCalls = 5;  // Open, identity, signature, version, identity.
  EXPECT_EQ(files->counts().in_background, kLazyCalls);
  EXPECT_EQ(files->counts().in_foreground, 0);
  EXPECT_EQ(starts, 2);
  EXPECT_EQ(starts_in_background, 0);
  files->Set(kPath, {.id = 2});
  check(Priority::kNormal);
  EXPECT_EQ(files->counts().in_background, kLazyCalls);
  EXPECT_GT(files->counts().in_foreground, 0);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// The check runs, and no I/O thread can start for its answer: `done` gets the reason.
TEST(EnricherThreadTest, AnAnswerWithoutAThreadIsAnError) {
  test_support::RecordingLogSink log;
  std::atomic<int> starts{0};
  workers::Workers workers({.before_thread_start =
                                [&starts] {
                                  if (++starts > 1) {
                                    throw std::runtime_error("mock start");
                                  }
                                }},
                           log);
  const auto files = std::make_shared<FakeFiles>();
  files->Set(kPath, {.id = 1});
  Enricher enricher(workers, files);
  Answer answer;
  static_cast<void>(enricher.Request(SignatureOf(kPath), answer.Done()));
  const std::wstring error =
      answer.WaitError().transform(&Error::ToString).value_or(std::wstring());
  EXPECT_TRUE(error.contains(L"mock start")) << error;
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// No thread can start: the request fails at once, its `done` uncalled.
TEST(EnricherThreadTest, ARequestWithoutAThreadThrows) {
  test_support::RecordingLogSink log;
  workers::Workers workers({.before_thread_start = [] { throw std::runtime_error("mock start"); }},
                           log);
  const auto files = std::make_shared<FakeFiles>();
  files->Set(kPath, {.id = 1});
  Enricher enricher(workers, files);
  Answer answer;
  EXPECT_THROW(static_cast<void>(enricher.Request(SignatureOf(kPath), answer.Done())),
               std::runtime_error);
  EXPECT_TRUE(answer.gone());
  EXPECT_EQ(answer.Wait(), nullptr);
}

}  // namespace
}  // namespace qi::enrich
