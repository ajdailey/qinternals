// The Processes tab's file checks: which rows are read for which column or highlight, hidden and
// minimized, a reused PID, the option, the sort by a file column, Verify Signature and Stop.

#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "files_fakes.h"
#include "processes_fixture.h"
#include "qi/common/process_key.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/processes_controller.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::controllers {
namespace {

using snapshot::ProcessColumn;

constexpr const wchar_t* kPathA = L"C:\\mock\\a.exe";
constexpr const wchar_t* kPathB = L"C:\\mock\\b.exe";
constexpr ProcessKey kJoined{.pid = 300, .create_time = 3000};

class ProcessesFilesTest : public ProcessesControllerTest {
 protected:
  // kMockProcess runs a.exe and kOtherProcess b.exe.
  [[nodiscard]] static history::Latest TwoFiles(std::uint64_t ticks,
                                                const ProcessKey& first = kMockProcess) {
    auto processes = std::make_shared<snapshot::ProcessSnapshot>();
    for (const auto& [key, path] : {std::pair(first, kPathA), std::pair(kOtherProcess, kPathB)}) {
      snapshot::ProcessRow row;
      row.key = key;
      row.name = L"mock.exe";
      row.image_path = std::wstring(path);
      processes->rows.push_back(row);
    }
    return {.processes = processes,
            .system = std::make_shared<const snapshot::SystemSnapshot>(),
            .ticks = ticks};
  }
  // The controller with `columns` beside Process and the packed highlight `packed`, two processes
  // shown and the first on screen.
  void ShowWith(const std::vector<ProcessColumn>& columns, bool packed) {
    services::ProcessesViewChoice choice;
    choice.columns = snapshot::ColumnLayout().WithShown(columns);
    choice.highlights.Switch(snapshot::HighlightCategory::kPacked, packed);
    settings().set_processes_view(choice);
    controller().Start();
    signatures().Start(
        [this](const services::SignatureOptions& options) { controller().SetSignatures(options); });
    ShowFiles(TwoFiles(1));
    controller().ShowOnScreen({kMockProcess});
  }
  [[nodiscard]] const enrich::FileFacts* FactsOf(const ProcessKey& process) {
    return snapshot::FindFacts(controller().state().files.get(), {.process = process});
  }
  void Answer(const std::wstring& path, const std::wstring& signer) {
    files().Answer({{path, SignedFacts(signer)}});
  }
  // The row of `process` in the pair shown.
  [[nodiscard]] snapshot::ProcessRow RowOf(const ProcessKey& process) const {
    const snapshot::ProcessRow* row = shown_->Find(process);
    return row != nullptr ? *row : snapshot::ProcessRow{};
  }
  void ShowFiles(const history::Latest& pair) {
    shown_ = pair.processes;
    ShowPair(pair);
  }
  // Completes the arrangement in flight; false without one.
  bool Arranged() {
    const bool completed = service().CompleteArrange();
    dispatcher().Drain();
    return completed;
  }

 private:
  std::shared_ptr<const snapshot::ProcessSnapshot> shown_;
};

TEST_F(ProcessesFilesTest, OnlyWhatShowsIsReadAndOnlyOnScreen) {
  ShowWith({}, false);
  EXPECT_EQ(files().requests(), 0) << "no file column, no highlight";
  controller().SetColumns(snapshot::ColumnLayout().WithShown(std::vector{ProcessColumn::kCompany}));
  ASSERT_EQ(files().paths(), std::vector<std::wstring>{kPathA}) << "the row on screen alone";
  EXPECT_EQ(files().open().front().wants, services::FileWants{.version = true});
  Answer(kPathA, L"mock a");
  ASSERT_NE(FactsOf(kMockProcess), nullptr);
  EXPECT_EQ(controller().state().files_left, 0U);
  EXPECT_FALSE(Arranged()) << "an answer moves no row";
  controller().ShowOnScreen({kOtherProcess});
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kPathB});
  EXPECT_EQ(controller().state().files_left, 1U);
  EXPECT_EQ(controller().state().busy_count, 0U) << "a lazy read is never busy";
}

TEST_F(ProcessesFilesTest, NothingIsReadWhileHiddenOrMinimized) {
  ShowWith({ProcessColumn::kDescription}, false);
  controller().SetMinimized(true);
  EXPECT_TRUE(files().paths().empty());
  controller().SetMinimized(false);
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kPathA});
  controller().SetVisible(false);
  EXPECT_TRUE(files().paths().empty());
  EXPECT_EQ(controller().state().files_left, 0U);
}

// A process with a used PID is another row: it has no facts until its own answer. The old one
// keeps its facts while it shows as exiting, asked nothing, and loses them with its row.
TEST_F(ProcessesFilesTest, AReusedPidHasNoFactsOfTheOldProcess) {
  ShowWith({ProcessColumn::kDescription}, false);
  Answer(kPathA, L"mock a");
  const ProcessKey reused{.pid = kMockProcess.pid, .create_time = 5000};
  ShowFiles(TwoFiles(2, reused));
  controller().ShowOnScreen({kMockProcess, reused});
  EXPECT_EQ(FactsOf(reused), nullptr);
  ASSERT_NE(FactsOf(kMockProcess), nullptr) << "exiting, still shown";
  EXPECT_EQ(DescriptionIn(*FactsOf(kMockProcess)), L"mock a");
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kPathA}) << "for the new process alone";
  ShowFiles(TwoFiles(3, reused));
  controller().ShowOnScreen({reused});
  EXPECT_EQ(FactsOf(kMockProcess), nullptr) << "forgotten with its row";
}

// Verify Signatures turned on shows Verified Signer, saved as the user's choice; turned off, the
// columns stay. The options the program starts with add no column.
TEST_F(ProcessesFilesTest, TurningVerifyOnShowsTheSignerColumn) {
  controller().Start();
  signatures().Start(
      [this](const services::SignatureOptions& options) { controller().SetSignatures(options); });
  EXPECT_FALSE(controller().state().columns.Shows(ProcessColumn::kSigner)) << "the default layout";
  signatures().ToggleVerify();
  EXPECT_TRUE(controller().state().columns.Shows(ProcessColumn::kSigner));
  EXPECT_TRUE(settings().processes_view().columns.Shows(ProcessColumn::kSigner)) << "saved";
  signatures().ToggleVerify();
  EXPECT_TRUE(controller().state().columns.Shows(ProcessColumn::kSigner));
}

// Nothing is checked for a signature until the option is on; turned off, the column is empty.
TEST_F(ProcessesFilesTest, TheSignerColumnFollowsTheOption) {
  ShowWith({ProcessColumn::kSigner}, false);
  EXPECT_EQ(files().requests(), 0);
  EXPECT_FALSE(controller().state().verify_signatures);
  signatures().ToggleVerify();
  ASSERT_EQ(files().open().size(), 1U);
  EXPECT_EQ(files().open().front().wants.mode, native::RevocationMode::kOnline);
  EXPECT_TRUE(controller().state().checks_signatures);
  // Turned off during the check, the servers are asked no more.
  signatures().ToggleOnline();
  ASSERT_EQ(files().open().size(), 1U);
  EXPECT_EQ(files().open().front().wants.mode, native::RevocationMode::kCacheOnly);
  Answer(kPathA, L"mock a");
  EXPECT_TRUE(FactsOf(kMockProcess)->signature);
  signatures().ToggleVerify();
  EXPECT_FALSE(FactsOf(kMockProcess)->signature);
  EXPECT_TRUE(files().paths().empty());
}

// A sign found arranges the rows again, and the request carries it.
TEST_F(ProcessesFilesTest, APackerSignArrangesTheRowsAgain) {
  ShowWith({}, true);
  enrich::FileFacts packed;
  packed.packed = std::optional(enrich::PackedSign{.section = L"UPX0"});
  files().Answer({{kPathA, std::make_shared<const enrich::FileFacts>(packed)}});
  const snapshot::ArrangeRequest& request = service().requests().back();
  EXPECT_NE(
      snapshot::PackedSignIn(snapshot::FindFacts(request.files.get(), {.process = kMockProcess})),
      nullptr);
  EXPECT_FALSE(service().arranging_busy());
  EXPECT_TRUE(Arranged());
}

// A sort by a file column reads every process's file and says so. The rows move when the user
// sorts and once more when the last answer is in, not at the ones between.
TEST_F(ProcessesFilesTest, ASortByAFileColumnMovesTheRowsWhenEveryAnswerIsIn) {
  ShowWith({ProcessColumn::kDescription}, false);
  Answer(kPathA, L"mock a");
  controller().SortBy(ProcessColumn::kDescription);
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kPathB}) << "the row off screen too";
  ASSERT_EQ(notices().notices().size(), 1U);
  EXPECT_EQ(notices().notices().front(),
            (Notice{.kind = NoticeKind::kSortReadsFiles, .detail = L"1"}));
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_NE(
      snapshot::FindFacts(service().requests().back().sort_files.get(), {.process = kMockProcess}),
      nullptr)
      << "what is known when the user sorts";
  ASSERT_TRUE(Arranged());

  // A new process joins: its answer is asked for, and the rows keep their places without it.
  history::Latest next = TwoFiles(2);
  auto processes = std::make_shared<snapshot::ProcessSnapshot>(*next.processes);
  snapshot::ProcessRow joined;
  joined.key = kJoined;
  joined.image_path = std::wstring(L"C:\\mock\\c.exe");
  processes->rows.push_back(joined);
  next.processes = processes;
  ShowPair(next);
  controller().ShowOnScreen({kMockProcess});
  Answer(kPathB, L"mock b");
  EXPECT_FALSE(Arranged()) << "c.exe is still out";
  ShowPair([&next] {
    next.ticks = 3;
    return next;
  }());
  EXPECT_EQ(
      snapshot::FindFacts(service().requests().back().sort_files.get(), {.process = kOtherProcess}),
      nullptr)
      << "a new pair does not move b.exe either";
  Answer(L"C:\\mock\\c.exe", L"mock c");
  ASSERT_TRUE(Arranged()) << "the last one";
  EXPECT_EQ(service().requests().back().sort_files->size(), 3U);
}

// The user's check: whatever the options, its verdict is in the column, and the notice names it.
TEST_F(ProcessesFilesTest, VerifySignatureShowsItsResult) {
  ShowWith({ProcessColumn::kSigner, ProcessColumn::kDescription}, false);
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kPathA});
  controller().VerifySignature(RowOf(kMockProcess));
  EXPECT_TRUE(files().paths().empty()) << "the lazy request goes";
  ASSERT_EQ(files().verified().size(), 1U);
  EXPECT_EQ(files().verified().front().first.path, kPathA);
  EXPECT_EQ(files().verified().front().first.process, kMockProcess);
  static_cast<void>(files().verify().Complete(dispatcher(), SignedFacts(L"Mock Signer")));
  dispatcher().Drain();
  EXPECT_EQ(SignerIn(*FactsOf(kMockProcess)), L"Mock Signer");
  EXPECT_EQ(notices().notices().back().detail, L"mock.exe: verified: Mock Signer");
  EXPECT_TRUE(files().paths().empty()) << "the version came with it";
  snapshot::ProcessRow fileless;
  fileless.key = kJoined;
  controller().VerifySignature(fileless);
  EXPECT_EQ(files().verified().size(), 1U) << "no file";
}

// A check the command refuses, one already running, drops no lazy request of its file.
TEST_F(ProcessesFilesTest, ARefusedCheckLeavesTheLazyRequests) {
  ShowWith({ProcessColumn::kDescription}, false);
  controller().ShowOnScreen({kMockProcess, kOtherProcess});
  controller().VerifySignature(RowOf(kOtherProcess));
  controller().VerifySignature(RowOf(kMockProcess));
  EXPECT_EQ(files().verified().size(), 1U);
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kPathA});
}

// Stop in the task list ends the signature checks; the rows say so until asked again.
TEST_F(ProcessesFilesTest, StoppedRowsAreListed) {
  ShowWith({ProcessColumn::kSigner}, false);
  signatures().ToggleVerify();
  controller().StopFiles();
  EXPECT_EQ(controller().state().files_stopped,
            std::vector<snapshot::FileRowKey>{{.process = kMockProcess}});
}

TEST_F(ProcessesFilesTest, StopFilesEndsTheReadsAsked) {
  ShowWith({ProcessColumn::kDescription}, false);
  controller().StopFiles();
  EXPECT_TRUE(files().paths().empty());
  EXPECT_EQ(controller().state().files_left, 0U);
  controller().ShowOnScreen({kMockProcess});
  EXPECT_TRUE(files().paths().empty());
  controller().SortBy(ProcessColumn::kDescription);
  EXPECT_EQ(files().paths().size(), 2U) << "the user asks for them again";
}

TEST_F(ProcessesFilesTest, StopDropsTheReads) {
  ShowWith({ProcessColumn::kDescription}, false);
  controller().Stop();
  EXPECT_TRUE(files().paths().empty());
  controller().ShowOnScreen({kOtherProcess});
  controller().VerifySignature(RowOf(kMockProcess));
  EXPECT_TRUE(files().paths().empty());
  EXPECT_TRUE(files().verified().empty());
}

}  // namespace
}  // namespace qi::controllers
