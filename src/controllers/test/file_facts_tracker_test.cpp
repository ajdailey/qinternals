// FileFactsTracker on a ManualDispatcher with a fake service: the rows needed alone, what each is
// asked, dropped requests, the modes, the rechecks, a reused row, the user's own check and Stop.

#include "qi/controllers/file_facts_tracker.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "fakes.h"
#include "files_fakes.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/services/file_facts_service.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

using native::RevocationMode;
using std::chrono::minutes;

constexpr const wchar_t* kPathA = L"C:\\mock\\a.exe";
constexpr const wchar_t* kPathB = L"C:\\mock\\b.exe";
constexpr services::FileWants kContents{.version = true, .packed = true};
constexpr services::FileWants kEverything{
    .signature = true, .version = true, .packed = true, .mode = RevocationMode::kOnline};

constexpr std::uint32_t kPidA = 100;
constexpr std::uint32_t kPidB = 200;

[[nodiscard]] FileRow RowAt(std::uint32_t pid, const std::wstring& path) {
  return {.key = {.process = {.pid = pid, .create_time = pid}}, .file = {.path = path}};
}

class FileFactsTrackerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  // Two rows with a file each.
  [[nodiscard]] const FileRow& row_a() const noexcept { return row_a_; }
  [[nodiscard]] const FileRow& row_b() const noexcept { return row_b_; }
  [[nodiscard]] FakeFileFactsService& service() noexcept { return service_; }
  [[nodiscard]] FileFactsTracker& tracker() noexcept { return tracker_; }
  void Advance(std::chrono::steady_clock::duration by) { now_ += by; }
  [[nodiscard]] int changes() const noexcept { return changes_; }
  [[nodiscard]] int packed_changes() const noexcept { return packed_changes_; }
  [[nodiscard]] const enrich::FileFacts* FactsOf(const FileRow& row) const {
    return snapshot::FindFacts(tracker_.facts().get(), row.key);
  }
  [[nodiscard]] std::wstring DescriptionOf(const FileRow& row) const {
    const enrich::FileFacts* facts = FactsOf(row);
    return facts == nullptr ? std::wstring(L"none") : DescriptionIn(*facts);
  }
  [[nodiscard]] std::wstring SignerOf(const FileRow& row) const {
    const enrich::FileFacts* facts = FactsOf(row);
    return facts != nullptr && facts->signature ? facts->signature->signer : std::wstring(L"none");
  }

 private:
  FileRow row_a_ = RowAt(kPidA, kPathA);
  FileRow row_b_ = RowAt(kPidB, kPathB);
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeFileFactsService service_{check_, dispatcher_};
  std::chrono::steady_clock::time_point now_{std::chrono::hours(1)};
  int changes_ = 0;
  int packed_changes_ = 0;
  FileFactsTracker tracker_{service_,
                            [this](bool packed) {
                              ++changes_;
                              packed_changes_ += packed ? 1 : 0;
                            },
                            [this] { return now_; }};
};

// Nothing is asked while inactive or for a row without a file, and an answer is asked for once,
// however many snapshots show the row.
TEST_F(FileFactsTrackerTest, ARowIsAskedForOnce) {
  tracker().SetWants(kContents);
  tracker().Show({row_a(), RowAt(kPidB + 1, L"")});
  EXPECT_EQ(service().requests(), 0) << "not active";
  tracker().SetActive(true);
  EXPECT_EQ(service().paths(), std::vector<std::wstring>{kPathA});
  EXPECT_EQ(service().open().front().wants, kContents);
  EXPECT_EQ(tracker().left(), 1U);
  EXPECT_FALSE(tracker().checks_signatures());
  tracker().Show({row_a()});
  EXPECT_EQ(service().requests(), 1);
  service().Answer({{kPathA, SignedFacts(L"mock a")}});
  EXPECT_EQ(changes(), 1);
  EXPECT_EQ(tracker().left(), 0U);
  EXPECT_EQ(DescriptionOf(row_a()), L"mock a");
  tracker().Show({row_a()});
  EXPECT_EQ(service().requests(), 1);
}

// The contents of every row come before the signatures, which wait for servers.
TEST_F(FileFactsTrackerTest, SignaturesAreAskedForLastAndApart) {
  tracker().SetActive(true);
  tracker().SetWants(kEverything);
  tracker().Show({row_a(), row_b()});
  EXPECT_EQ(service().paths(), (std::vector<std::wstring>{kPathA, kPathB, kPathA, kPathB}));
  EXPECT_FALSE(service().open().at(1).wants.signature);
  EXPECT_TRUE(service().open().at(2).wants.signature);
  EXPECT_EQ(service().open().at(2).wants.mode, RevocationMode::kOnline);
  EXPECT_EQ(tracker().left(), 2U) << "rows, not requests";
  EXPECT_TRUE(tracker().checks_signatures());
}

TEST_F(FileFactsTrackerTest, AScrolledAwayOrHiddenRowIsDropped) {
  tracker().SetActive(true);
  tracker().SetWants(kContents);
  tracker().Show({row_a()});
  tracker().Show({row_b()});
  EXPECT_EQ(service().paths(), std::vector<std::wstring>{kPathB});
  tracker().SetActive(false);
  EXPECT_TRUE(service().paths().empty());
  tracker().Show({row_a()});
  EXPECT_TRUE(service().paths().empty());
  tracker().SetActive(true);
  EXPECT_EQ(service().paths(), std::vector<std::wstring>{kPathA});
}

// Asked with the servers again once the option turns on; the other way round the verdict stands.
// What was asked under the old option is not waited for.
TEST_F(FileFactsTrackerTest, TheModeDecidesWhichVerdictsStand) {
  services::FileWants wants{.signature = true, .mode = RevocationMode::kCacheOnly};
  tracker().SetActive(true);
  tracker().SetWants(wants);
  tracker().Show({row_a(), row_b()});
  service().Answer({{kPathA, SignedFacts(L"mock cached")}});
  wants.mode = RevocationMode::kOnline;
  tracker().SetWants(wants);
  ASSERT_EQ(service().open().size(), 2U);
  for (const FakeFileFactsService::Open& request : service().open()) {
    EXPECT_EQ(request.wants.mode, RevocationMode::kOnline);
  }
  EXPECT_EQ(SignerOf(row_a()), L"mock cached") << "shown until the other answer is in";
  service().Answer({{kPathA, SignedFacts(L"mock online")}});
  EXPECT_EQ(SignerOf(row_a()), L"mock online");
  wants.mode = RevocationMode::kCacheOnly;
  tracker().SetWants(wants);
  EXPECT_EQ(service().paths(), std::vector<std::wstring>{kPathB}) << "the online verdict stands";
}

// An answer another check can change is asked for again 1 and 10 minutes after, then never.
TEST_F(FileFactsTrackerTest, AnAnswerThatDoesNotLastIsAskedForAgainABoundedNumberOfTimes) {
  tracker().SetActive(true);
  tracker().SetWants({.signature = true, .mode = RevocationMode::kOnline});
  tracker().Show({row_a()});
  service().Answer({{kPathA, SignedFacts(L"mock 0")}}, false);
  int requests = 1;
  for (const minutes delay : kFileRechecks) {
    Advance(delay - std::chrono::seconds(1));
    tracker().Show({row_a()});
    EXPECT_EQ(service().requests(), requests) << "before " << delay.count() << " min";
    Advance(std::chrono::seconds(1));
    tracker().Show({row_a()});
    EXPECT_EQ(service().requests(), ++requests) << delay.count() << " min after";
    EXPECT_EQ(SignerOf(row_a()), L"mock 0") << "shown meanwhile";
    service().Answer({{kPathA, SignedFacts(L"mock 0")}}, false);
  }
  Advance(std::chrono::days(1));
  tracker().Show({row_a()});
  EXPECT_EQ(service().requests(), requests);
  tracker().SetWants({.signature = true, .mode = RevocationMode::kCacheOnly});
  EXPECT_EQ(service().requests(), requests + 1) << "another question, with rechecks of its own";
}

// A recheck dropped before its answer, by a scroll or a hidden tab, is not used up.
TEST_F(FileFactsTrackerTest, ADroppedRecheckIsNotCounted) {
  tracker().SetActive(true);
  tracker().SetWants({.signature = true, .mode = RevocationMode::kOnline});
  tracker().Show({row_a()});
  service().Answer({{kPathA, SignedFacts(L"mock 0")}}, false);
  Advance(kFileRechecks.front());
  tracker().Show({row_a()});
  ASSERT_EQ(service().requests(), 2);
  tracker().Show({});
  tracker().Show({row_a()});
  EXPECT_EQ(service().requests(), 3) << "asked again at once";
  for (std::size_t answered = 0; answered < kFileRechecks.size(); ++answered) {
    service().Answer({{kPathA, SignedFacts(L"mock 0")}}, false);
    Advance(std::chrono::days(1));
    tracker().Show({row_a()});
  }
  EXPECT_EQ(service().requests(), 4) << "two rechecks answered, then none";
}

// After Recheck, a needed row's file is opened for its identity: the same file asks nothing more;
// another one is asked for again while the old facts show; what the list does not want goes.
TEST_F(FileFactsTrackerTest, ARecheckFindsAnotherFileAtTheSamePath) {
  constexpr std::uint64_t kFirst = 1;
  constexpr std::uint64_t kReplaced = 2;
  tracker().SetActive(true);
  tracker().SetWants({.signature = true, .mode = RevocationMode::kCacheOnly});
  tracker().Show({row_a()});
  service().Answer({{kPathA, FromFile(SignedFacts(L"mock signed"), kFirst)}});
  tracker().Recheck();
  tracker().Show({row_a()});
  ASSERT_EQ(service().open().size(), 1U);
  EXPECT_FALSE(service().open().front().wants.any()) << "the identity alone";
  EXPECT_EQ(tracker().left(), 0U) << "no task for it";
  service().Answer({{kPathA, FromFile(SignedFacts(L"mock signed"), kFirst)}});
  EXPECT_TRUE(service().open().empty()) << "the same file";
  tracker().Recheck();
  tracker().Show({row_a()});
  service().Answer({{kPathA, FromFile(SignedFacts(L"mock signed"), kReplaced)}});
  ASSERT_EQ(service().open().size(), 1U);
  EXPECT_TRUE(service().open().front().wants.signature) << "another file: checked again";
  EXPECT_EQ(SignerOf(row_a()), L"mock signed") << "shown until the answer";
  service().Answer({{kPathA, FromFile(SignedFacts(L"mock unsigned"), kReplaced)}});
  EXPECT_EQ(SignerOf(row_a()), L"mock unsigned");

  tracker().SetWants({});  // The option off: a verdict by hand stays, unless the file changes.
  tracker().Keep(row_b(), FromFile(SignedFacts(L"mock b"), kFirst));
  tracker().Recheck();
  tracker().Show({row_b()});
  service().Answer({{kPathB, FromFile(SignedFacts(L"mock b"), kReplaced)}});
  EXPECT_EQ(FactsOf(row_b()), nullptr);
  EXPECT_TRUE(service().open().empty()) << "nothing wanted: nothing asked";
}

// On FAT a file moved into another's directory entry takes its identity: a recheck there asks for
// the facts again, as for another file.
TEST_F(FileFactsTrackerTest, ARecheckOnFatAsksAgainAtTheSameIdentity) {
  static constexpr std::uint64_t kId = 1;
  const auto on_fat = [](const services::FileFactsPointer& facts) {
    enrich::FileFacts read = *FromFile(facts, kId);
    read.entry_place_ids = true;
    return std::make_shared<const enrich::FileFacts>(std::move(read));
  };
  tracker().SetActive(true);
  tracker().SetWants({.signature = true, .mode = RevocationMode::kCacheOnly});
  tracker().Show({row_a()});
  service().Answer({{kPathA, on_fat(SignedFacts(L"mock signed"))}});
  tracker().Recheck();
  tracker().Show({row_a()});
  ASSERT_EQ(service().open().size(), 1U);
  EXPECT_FALSE(service().open().front().wants.any()) << "the identity alone";
  service().Answer({{kPathA, on_fat(SignedFacts(L"mock signed"))}});  // Swapped in, same ID.
  ASSERT_EQ(service().open().size(), 1U);
  EXPECT_TRUE(service().open().front().wants.signature) << "checked again";
  service().Answer({{kPathA, on_fat(SignedFacts(L"mock unsigned"))}});
  EXPECT_EQ(SignerOf(row_a()), L"mock unsigned");
}

// On FAT a signature check still open at the next recheck stands: a check slower than the rechecks
// answers.
TEST_F(FileFactsTrackerTest, AnOpenCheckOnFatOutlastsTheNextRecheck) {
  static constexpr std::uint64_t kId = 1;
  const auto on_fat = [](const services::FileFactsPointer& facts) {
    enrich::FileFacts read = *FromFile(facts, kId);
    read.entry_place_ids = true;
    return std::make_shared<const enrich::FileFacts>(std::move(read));
  };
  tracker().SetActive(true);
  tracker().SetWants({.signature = true, .mode = RevocationMode::kCacheOnly});
  tracker().Show({row_a()});
  service().Answer({{kPathA, on_fat(SignedFacts(L"mock signed"))}});
  tracker().Recheck();
  tracker().Show({row_a()});
  service().Answer({{kPathA, on_fat(SignedFacts(L"mock signed"))}});
  ASSERT_EQ(service().open().size(), 1U);
  const std::uint64_t check = service().open().front().id;
  tracker().Recheck();
  tracker().Show({row_a()});
  ASSERT_EQ(service().open().size(), 2U) << "the check and the identity";
  service().AnswerIdentities({{kPathA, on_fat(SignedFacts(L"mock signed"))}});
  ASSERT_EQ(service().open().size(), 1U);
  EXPECT_EQ(service().open().front().id, check) << "the open check kept";
  service().Answer({{kPathA, on_fat(SignedFacts(L"mock unsigned"))}});
  EXPECT_EQ(SignerOf(row_a()), L"mock unsigned");
}

// Another file under one key, as a base used again gives, starts again without the old facts.
TEST_F(FileFactsTrackerTest, ARowWithAnotherFileStartsAgain) {
  tracker().SetActive(true);
  tracker().SetWants(kContents);
  tracker().Show({row_a()});
  service().Answer({{kPathA, SignedFacts(L"mock a")}});
  const FileRow reused{.key = row_a().key, .file = row_b().file};
  tracker().Show({reused});
  EXPECT_EQ(FactsOf(reused), nullptr);
  EXPECT_EQ(service().paths(), std::vector<std::wstring>{kPathB});
  tracker().Forget([](const FileRow& /*row*/) { return true; });
  EXPECT_TRUE(service().paths().empty());
}

// A packer sign found, or a read that failed, changes a highlight; the absence of one does not.
TEST_F(FileFactsTrackerTest, OnlyAVisiblePackerSignIsReported) {
  tracker().SetActive(true);
  tracker().SetWants(kContents);
  tracker().Show({row_a(), row_b()});
  service().Answer({{kPathA, SignedFacts(L"mock a")}});
  EXPECT_EQ(packed_changes(), 0);
  enrich::FileFacts packed = *SignedFacts(L"mock b");
  packed.packed = std::optional(enrich::PackedSign{.section = L"UPX0"});
  service().Answer({{kPathB, std::make_shared<const enrich::FileFacts>(packed)}});
  EXPECT_EQ(packed_changes(), 1);
}

// The user's check of a file drops the lazy requests for it, on every row, and holds them back
// until it ends. Its verdict shows although the list asks for none.
TEST_F(FileFactsTrackerTest, TheUsersCheckComesFirstAndItsResultShows) {
  const FileRow twin{.key = row_b().key, .file = row_a().file};
  tracker().SetActive(true);
  tracker().SetWants(kContents);
  tracker().Show({row_a(), twin});
  EXPECT_EQ(service().open().size(), 2U);
  tracker().Hold(row_a().file);
  EXPECT_TRUE(service().open().empty());
  tracker().Show({row_a(), twin});
  EXPECT_TRUE(service().open().empty());
  tracker().Keep(row_a(), SignedFacts(L"mock signer"));
  tracker().Release();
  EXPECT_EQ(service().open().size(), 2U) << "the packer sign is still wanted";
  EXPECT_EQ(SignerOf(row_a()), L"mock signer");
  EXPECT_EQ(SignerOf(twin), L"none") << "the row the user chose";
  tracker().ForgetSignatures();
  EXPECT_EQ(SignerOf(row_a()), L"none");
  EXPECT_EQ(DescriptionOf(row_a()), L"mock signer");
}

// A row whose check Stop ended says so.
TEST_F(FileFactsTrackerTest, AStoppedRowIsListed) {
  tracker().SetActive(true);
  tracker().SetWants({.signature = true});
  tracker().Show({row_a()});
  tracker().StopAsking();
  EXPECT_EQ(tracker().stopped(), std::vector{row_a().key});
  tracker().AskAgain();
  EXPECT_TRUE(tracker().stopped().empty());
}

// Stopped rows are not asked for again until the user asks for something else.
TEST_F(FileFactsTrackerTest, StoppedRowsStayStopped) {
  tracker().SetActive(true);
  tracker().SetWants(kContents);
  tracker().Show({row_a()});
  tracker().StopAsking();
  EXPECT_EQ(tracker().left(), 0U);
  tracker().Show({row_a(), row_b()});
  EXPECT_EQ(service().paths(), std::vector<std::wstring>{kPathB}) << "a row not asked for before";
  tracker().AskAgain();
  EXPECT_EQ(service().paths(), (std::vector<std::wstring>{kPathB, kPathA}));
}

TEST_F(FileFactsTrackerTest, StopDropsEveryRequest) {
  tracker().SetActive(true);
  tracker().SetWants(kEverything);
  tracker().Show({row_a()});
  tracker().Stop();
  EXPECT_TRUE(service().open().empty());
  tracker().Show({row_b()});
  EXPECT_TRUE(service().open().empty());
  EXPECT_EQ(changes(), 0);
}

}  // namespace
}  // namespace qi::controllers
