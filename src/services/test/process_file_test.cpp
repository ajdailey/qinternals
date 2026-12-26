// A process's file checked as the window checks it, on this system: the image path a snapshot read
// before the program renamed its file, and the file the program runs.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

#include "enricher_fakes.h"
#include "module_checks.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/native/devices.h"
#include "qi/native/text.h"
#include "qi/services/checked_file.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

// A program renames its running file and puts a file that is no program at the old path. Its row
// from a snapshot taken before keeps the old path; its check reads the program it runs.
TEST(ProcessFileTest, ASnapshotBeforeARenameGivesTheFileTheProgramRuns) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path started = dir.path() / L"mockstarted.exe";
  const std::filesystem::path moved = dir.path() / L"mockmoved.exe";
  std::filesystem::copy_file(
      std::filesystem::path(test_support::ValueOf(native::WindowsDirectory()).value_or(L"")) /
          L"System32" / L"cmd.exe",
      started);
  const test_support::SuspendedChild child(L"\"" + started.wstring() + L"\" /d /k");
  ASSERT_TRUE(child.started());
  snapshot::ProcessSnapshotter snapshotter(
      std::make_unique<snapshot::NtProcessList>(), std::make_unique<snapshot::NtProcessorSource>(),
      std::make_unique<snapshot::NativeProcessOpener>(), snapshot::NativeAccountLookup(),
      std::make_unique<snapshot::UnavailableGuiResources>(),
      std::make_unique<snapshot::NativeServiceList>());
  const Result<std::shared_ptr<const snapshot::ProcessSnapshot>> taken =
      snapshotter.Take(snapshot::ColumnSet().With(snapshot::Column::kImagePath), std::stop_token());
  ASSERT_TRUE(taken) << taken.error().ToString();
  const auto row =
      std::ranges::find((*taken)->rows, child.id(),
                        [](const snapshot::ProcessRow& process) { return process.key.pid; });
  ASSERT_NE(row, (*taken)->rows.end());
  ASSERT_TRUE(row->image_path && *row->image_path);
  ASSERT_TRUE(native::EqualsIgnoringCase(**row->image_path, started.wstring()));
  std::filesystem::rename(started, moved);
  std::ofstream(started) << "mock, no program";

  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  enrich::Enricher enricher(workers, std::make_shared<enrich::SystemFiles>(
                                         std::make_shared<workers::DirectProcessReads>()));
  const auto facts_of = [&enricher](const CheckedFile& file) {
    enrich::test::Answer answer;
    static_cast<void>(enricher.Request({.file = detail::TargetOf(file),
                                        .signature = true,
                                        .version = true,
                                        .mode = native::RevocationMode::kCacheOnly,
                                        .priority = workers::Priority::kNormal},
                                       answer.Done()));
    const std::shared_ptr<const enrich::FileFacts> facts = answer.Wait();
    return facts ? *facts : enrich::FileFacts{};
  };
  const enrich::FileFacts process = facts_of({.path = **row->image_path, .process = row->key});
  EXPECT_TRUE(enrich::SignerKnown(enrich::test::SignatureIn(process)))
      << enrich::test::SignatureIn(process).error;
  EXPECT_EQ(enrich::test::VersionIn(process).company, L"Microsoft Corporation");
  const enrich::FileFacts path = facts_of({.path = **row->image_path});
  EXPECT_FALSE(enrich::SignerKnown(enrich::test::SignatureIn(path))) << "the file at the old path";
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::services
