// The shell services on Workers with a ManualDispatcher and a real Log: recent lines, the
// warning watch, the debug log file and its setting, Open Log Folder through a fake launcher,
// the diagnostics zip, the theme setting, About and the app mode.

#include "qi/services/shell_services.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <semaphore>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/log/log.h"
#include "qi/native/folders.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "shell_services_fixture.h"

namespace qi::services {
namespace {

using test_support::ScopedTempDir;

TEST(ShellServicesTest, RecentLinesArriveWithTheBusyCountLowered) {
  Harness harness;
  harness.log().Write(LogLevel::kInfo, L"test", L"mock line");
  Received<LogLines> received;
  static_cast<void>(harness.services().log->ReadRecentLines(kGeneration, harness.Guard(),
                                                            harness.Record(received)));
  harness.DrainUntil(received);
  ASSERT_TRUE(received.result && *received.result && **received.result);
  EXPECT_EQ(received.generation, kGeneration);
  EXPECT_EQ(received.busy_at_completion, 0U);
  const std::vector<std::wstring>& lines = ***received.result;
  ASSERT_FALSE(lines.empty());
  EXPECT_NE(lines.back().find(L"mock line"), std::wstring::npos);
}

TEST(ShellServicesTest, WarningsAreWatchedAndReset) {
  Harness harness;
  std::vector<std::uint64_t> counts;
  harness.services().log->WatchWarnings(
      kGeneration, [&counts](std::uint64_t /*generation*/, const Warnings& warnings) {
        counts.push_back(warnings.count);
      });
  ASSERT_TRUE(harness.dispatcher().WaitForPost(kBound));
  static_cast<void>(harness.dispatcher().Drain());
  harness.log().Write(LogLevel::kWarn, L"test", L"mock warning");
  ASSERT_TRUE(harness.dispatcher().WaitForPost(kBound));
  static_cast<void>(harness.dispatcher().Drain());
  harness.services().log->ResetWarnings();
  harness.log().Write(LogLevel::kError, L"test", L"mock error");
  ASSERT_TRUE(harness.dispatcher().WaitForPost(kBound));
  static_cast<void>(harness.dispatcher().Drain());
  EXPECT_EQ(counts, (std::vector<std::uint64_t>{0, 1, 1}));

  harness.services().log->StopWatchingWarnings();
  harness.log().Write(LogLevel::kWarn, L"test", L"unwatched warning");
  EXPECT_EQ(harness.dispatcher().queued(), 0U);
}

TEST(ShellServicesTest, TheDebugLogFileAttachesDetachesAndPersists) {
  Harness harness;
  Received<std::optional<std::wstring>> attached;
  static_cast<void>(harness.services().log->SetDebugLogFile(true, kGeneration, harness.Guard(),
                                                            harness.Record(attached)));
  harness.DrainUntil(attached);
  ASSERT_TRUE(attached.result && *attached.result && **attached.result);
  EXPECT_EQ(std::filesystem::path(***attached.result).filename(), L"qinternals.log");
  EXPECT_EQ(harness.services().log->log_file(), ***attached.result);
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) { return s.log_file(); }));

  Received<std::optional<std::wstring>> detached;
  static_cast<void>(harness.services().log->SetDebugLogFile(false, kGeneration, harness.Guard(),
                                                            harness.Record(detached)));
  harness.DrainUntil(detached);
  ASSERT_TRUE(detached.result && *detached.result);
  EXPECT_FALSE(**detached.result);
  EXPECT_EQ(harness.busy(), 0U);
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) { return !s.log_file(); }));
}

TEST(ShellServicesTest, WithoutASettingsFolderTheFileOperationsFail) {
  Harness harness(false);
  const std::uint64_t warnings = harness.log().WarningCount();
  Received<std::optional<std::wstring>> attached;
  static_cast<void>(harness.services().log->SetDebugLogFile(true, kGeneration, harness.Guard(),
                                                            harness.Record(attached)));
  harness.DrainUntil(attached);
  EXPECT_EQ(ErrorCode(attached.result), kErrorPathNotFound);

  Received<void> opened;
  static_cast<void>(
      harness.services().log->OpenLogFolder(kGeneration, harness.Guard(), harness.Record(opened)));
  harness.DrainUntil(opened);
  EXPECT_EQ(ErrorCode(opened.result), kErrorPathNotFound);

  Received<std::wstring> saved;
  static_cast<void>(
      harness.services().log->SaveDiagnostics(kGeneration, harness.Guard(), harness.Record(saved)));
  harness.DrainUntil(saved);
  EXPECT_EQ(ErrorCode(saved.result), kErrorPathNotFound);
  EXPECT_EQ(harness.log().WarningCount(), warnings + 3) << "each failure is logged";
  EXPECT_TRUE(harness.launcher().opened().empty());
  EXPECT_EQ(harness.busy(), 0U);
}

TEST(ShellServicesTest, OpenLogFolderCreatesItOwnerOnlyAndOpensIt) {
  Harness harness;
  Received<void> opened;
  static_cast<void>(
      harness.services().log->OpenLogFolder(kGeneration, harness.Guard(), harness.Record(opened)));
  harness.DrainUntil(opened);
  ASSERT_TRUE(opened.result && *opened.result);
  const std::vector<std::wstring> targets = harness.launcher().opened();
  ASSERT_EQ(targets.size(), 1U);
  EXPECT_EQ(std::filesystem::path(targets.front()).filename(), L"logs");
  const Result<bool> owner_only = native::HasOwnerOnlyAcl(targets.front());
  ASSERT_TRUE(owner_only);
  EXPECT_TRUE(*owner_only);
}

TEST(ShellServicesTest, SaveDiagnosticsWritesTheZipInTheSettingsFolder) {
  Harness harness;
  Received<std::wstring> saved;
  static_cast<void>(
      harness.services().log->SaveDiagnostics(kGeneration, harness.Guard(), harness.Record(saved)));
  harness.DrainUntil(saved);
  ASSERT_TRUE(saved.result && *saved.result);
  const std::filesystem::path zip(**saved.result);
  EXPECT_EQ(zip.extension(), L".zip");
  EXPECT_TRUE(std::filesystem::exists(zip));
  EXPECT_EQ(std::filesystem::path(zip).parent_path().filename(), harness.folder().filename());
  // The entries are stored without compression.
  std::ifstream file(zip, std::ios::binary);
  const std::string bytes(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>{});
  const std::string line(std::from_range, kSymbolsLine | std::views::transform([](wchar_t c) {
                                            return static_cast<char>(c);
                                          }));
  EXPECT_NE(bytes.find(line), std::string::npos);
}

TEST(ShellServicesTest, SaveThemeWritesViewTheme) {
  Harness harness;
  EXPECT_EQ(harness.services().settings->theme(), ThemeChoice::kSystem);
  harness.services().settings->SaveTheme(ThemeChoice::kLight);
  harness.services().settings->SaveTheme(ThemeChoice::kDark);
  EXPECT_EQ(harness.services().settings->theme(), ThemeChoice::kDark);
  EXPECT_TRUE(harness.SettingsReach(
      [](const settings::Settings& s) { return s.theme() == settings::ThemeSetting::kDark; }));
}

TEST(ShellServicesTest, SaveProcessesViewWritesItsKeys) {
  Harness harness;
  EXPECT_EQ(harness.services().settings->processes_view(), ProcessesViewChoice{});
  ProcessesViewChoice choice;
  choice.order = {.layout = snapshot::ProcessLayout::kFlat,
                  .column = snapshot::ProcessColumn::kCpu,
                  .direction = snapshot::SortDirection::kDescending};
  choice.show_pseudo_rows = false;
  harness.services().settings->SaveProcessesView(choice);
  EXPECT_EQ(harness.services().settings->processes_view(), choice);
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) {
    return s.Value(settings::kProcessesOrderKey) == L"cpu.desc" &&
           s.Value(settings::kProcessesPseudoRowsKey) == L"false";
  }));
}

TEST(ShellServicesTest, AboutLinesAndTheProjectPage) {
  Harness harness;
  Received<AboutLines> about;
  static_cast<void>(
      harness.services().about->ReadAbout(kGeneration, harness.Guard(), harness.Record(about)));
  harness.DrainUntil(about);
  ASSERT_TRUE(about.result && *about.result && **about.result);
  ASSERT_FALSE((***about.result).empty());
  EXPECT_TRUE((***about.result).front().starts_with(L"QInternals "));
  EXPECT_EQ((***about.result).back(), kSymbolsLine);

  Received<void> opened;
  static_cast<void>(harness.services().about->OpenProjectPage(kGeneration, harness.Guard(),
                                                              harness.Record(opened)));
  harness.DrainUntil(opened);
  ASSERT_TRUE(opened.result && *opened.result);
  EXPECT_EQ(harness.launcher().opened(), std::vector<std::wstring>{std::wstring(kProjectUrl)});
}

TEST(ShellServicesTest, AppModeReads) {
  Harness harness;
  Received<bool> mode;
  static_cast<void>(
      harness.services().settings->ReadAppMode(kGeneration, BusyGuard(), harness.Record(mode)));
  harness.DrainUntil(mode);
  ASSERT_TRUE(mode.result);
  EXPECT_TRUE(*mode.result);
}

// A file of a later version leaves saving disabled at the load, before any choice.
TEST(ShellServicesTest, ALoadThatDisabledSavingIsDeliveredToTheWatchOnce) {
  Harness harness;
  std::ofstream(harness.folder() / settings::kSettingsFileName) << "version=2\n";
  const settings::PortableLocation location(harness.folder().wstring());
  settings::SettingsStore store(location, harness.log());
  static_cast<void>(store.Load());
  workers::Workers workers({}, harness.log());
  const ShellServices services = MakeShellServices({.workers = &workers,
                                                    .dispatcher = &harness.dispatcher(),
                                                    .log = &harness.log(),
                                                    .location = &location,
                                                    .store = &store,
                                                    .program = L"mock",
                                                    .probe_report = {}},
                                                   settings::Settings());
  std::vector<bool> for_the_run;
  services.settings->WatchSaves(kGeneration, [&for_the_run](std::uint64_t, const SaveState& state) {
    for_the_run.push_back(state.error.has_value() && state.for_the_run);
  });
  static_cast<void>(harness.dispatcher().Drain());
  EXPECT_EQ(for_the_run, std::vector<bool>{true});
  services.settings->SaveTheme(ThemeChoice::kDark);
  workers.Shutdown(workers::Trigger::kRunEnd);
  static_cast<void>(harness.dispatcher().Drain());
  EXPECT_EQ(for_the_run, std::vector<bool>{true}) << "the choice's save tells nothing new";
}

TEST(ShellServicesTest, ASettingsFolderTheRunMayNotUseIsDeliveredToTheWatch) {
  Harness harness(false);
  workers::Workers workers({}, harness.log());
  const ShellServices services = MakeShellServices({.workers = &workers,
                                                    .dispatcher = &harness.dispatcher(),
                                                    .log = &harness.log(),
                                                    .unusable_folder = L"C:\\mock local",
                                                    .program = L"mock",
                                                    .probe_report = {}},
                                                   settings::Settings());
  std::vector<std::wstring> folders;
  services.settings->WatchSaves(kGeneration, [&folders](std::uint64_t, const SaveState& state) {
    folders.push_back(state.unusable_folder);
    EXPECT_TRUE(state.for_the_run);
  });
  services.settings->SaveTheme(ThemeChoice::kDark);
  EXPECT_TRUE(services.symbols->default_cache().empty()) << "it would be under that folder";
  workers.Shutdown(workers::Trigger::kRunEnd);
  static_cast<void>(harness.dispatcher().Drain());
  EXPECT_EQ(folders, std::vector<std::wstring>{L"C:\\mock local"});
}

// The flush's completion finds the newest choice in the file, whatever save was queued before it.
TEST(ShellServicesTest, FlushCompletesWithTheNewestSettingsWritten) {
  Harness harness;
  harness.services().settings->SaveTheme(ThemeChoice::kLight);
  harness.services().settings->SaveTheme(ThemeChoice::kDark);
  Received<void> received;
  static_cast<void>(
      harness.services().settings->Flush(kGeneration, harness.Guard(), harness.Record(received)));
  harness.DrainUntil(received);
  ASSERT_TRUE(received.result);
  EXPECT_TRUE(*received.result);
  EXPECT_EQ(received.busy_at_completion, 0U);
  EXPECT_EQ(harness.SettingsNow().theme(), settings::ThemeSetting::kDark);

  Harness without(false);
  Received<void> nothing;
  static_cast<void>(
      without.services().settings->Flush(kGeneration, without.Guard(), without.Record(nothing)));
  without.DrainUntil(nothing);
  EXPECT_TRUE(nothing.result && *nothing.result) << "no settings folder: nothing to write";
}

// A settings file that cannot be replaced fails one flush, whichever write met it: the next has
// nothing left that can be saved.
TEST(ShellServicesTest, AFailedFlushReportsItsError) {
  Harness harness;
  std::filesystem::create_directory(harness.folder() / settings::kSettingsFileName);
  const auto flush = [&harness] {
    Received<void> received;
    static_cast<void>(
        harness.services().settings->Flush(kGeneration, harness.Guard(), harness.Record(received)));
    harness.DrainUntil(received);
    return received.result && *received.result;
  };
  harness.services().settings->SaveTheme(ThemeChoice::kDark);
  EXPECT_FALSE(flush());
  EXPECT_TRUE(flush());
}

}  // namespace
}  // namespace qi::services
