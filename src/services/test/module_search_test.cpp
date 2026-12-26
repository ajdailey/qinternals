// RunModuleSearch over fake sources: which queries read the image headers of a file on a share, and
// which check the files.

#include "module_search.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "enricher_fakes.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/modules.h"
#include "qi/paths/path_map.h"
#include "qi/pe/pe_image.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

constexpr std::uint32_t kSystemPid = 4;
constexpr std::uint64_t kBase = 0x1000;
constexpr const wchar_t* kOnShare = L"\\Device\\Mup\\mockserver\\share\\a.sys";

// The System process alone: its rows come from the driver list, with no process opened.
class SystemOnly final : public snapshot::ProcessList {
 public:
  [[nodiscard]] Result<snapshot::RawProcesses> Take(
      snapshot::ProcessHandleCache& /*handles*/) override {
    snapshot::ProcessRow row;
    row.key = ProcessKey{.pid = kSystemPid, .create_time = 1};
    row.name = L"System";
    return snapshot::RawProcesses{
        .rows = {row}, .system_times = {}, .taken = {}, .buffer_bytes = 0};
  }
};

class OneDriver final : public snapshot::KernelDriverList {
 public:
  [[nodiscard]] Result<std::vector<native::KernelDriver>> Read() override {
    return std::vector<native::KernelDriver>{{.base = kBase, .path = kOnShare}};
  }
};

// Records the files it is asked for; each is based at kBase.
class RecordingReader final : public snapshot::HeaderReader {
 public:
  explicit RecordingReader(std::shared_ptr<std::vector<std::wstring>> paths)
      : paths_(std::move(paths)) {}
  [[nodiscard]] Result<pe::ImageHeaders> Read(const std::wstring& path) override {
    paths_->push_back(path);
    pe::ImageHeaders headers;
    headers.image_base = kBase;
    return headers;
  }

 private:
  std::shared_ptr<std::vector<std::wstring>> paths_;
};

// One driver on a share, whose file has a good signature.
class ModuleSearchTest : public ::testing::Test {
 protected:
  void SetUp() override { files_->Set(std::wstring(L"\\\\?\\GLOBALROOT") + kOnShare, {.id = 1}); }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  // The rows `query` finds; empty after a test failure.
  [[nodiscard]] std::vector<FoundModule> Search(const ModuleQuery& query) {
    const Result<ModuleSearchResult> result =
        RunModuleSearch(sources_, query, std::nullopt, {}, std::stop_token());
    if (!result) {
      ADD_FAILURE() << result.error().ToString();
      return {};
    }
    EXPECT_EQ(result->modules, result->rows->size());
    return *result->rows;
  }
  [[nodiscard]] const std::vector<std::wstring>& headers_read() const { return *paths_; }
  [[nodiscard]] ModuleSearchSources& sources() { return sources_; }
  [[nodiscard]] int files_opened() const { return files_->counts().opened; }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  std::shared_ptr<std::vector<std::wstring>> paths_ = std::make_shared<std::vector<std::wstring>>();
  std::shared_ptr<enrich::test::FakeFiles> files_ = std::make_shared<enrich::test::FakeFiles>();
  enrich::Enricher enricher_{workers_, files_};
  ModuleSearchSources sources_{
      {.processes = std::make_unique<SystemOnly>(),
       .opener = std::make_unique<snapshot::NativeProcessOpener>(),
       .loader = std::make_unique<snapshot::RegionOnlyLoaderWalk>(L"mock"),
       .image_flags = std::make_unique<snapshot::UnavailableImageFlags>(L"mock"),
       .drivers = std::make_unique<OneDriver>(),
       .headers = std::make_unique<RecordingReader>(paths_),
       .system_views = std::make_unique<snapshot::UnavailableSystemViews>(L"mock")},
      std::make_unique<paths::SystemDeviceSource>(),
      enricher_};
};

TEST_F(ModuleSearchTest, HeadersOnAShareAreReadOnlyWhenTheQueryAsks) {
  const auto relocation = [this](const ModuleQuery& query) {
    const std::vector<FoundModule> rows = Search(query);
    return rows.size() == 1U ? std::optional(rows.front().row.relocation) : std::nullopt;
  };
  ModuleQuery query;
  EXPECT_EQ(relocation(query), snapshot::Relocation::kUnknown);
  EXPECT_TRUE(headers_read().empty());
  query.share_headers = true;
  EXPECT_EQ(relocation(query), snapshot::Relocation::kNone);
  EXPECT_EQ(headers_read(),
            std::vector<std::wstring>{std::wstring(L"\\\\?\\GLOBALROOT") + kOnShare});
}

// The result says what is missing of System's mapped files, unless the query leaves them all out.
TEST_F(ModuleSearchTest, SystemsMissingMappedFilesAreInTheResult) {
  const auto note = [this](const ModuleQuery& query) {
    return RunModuleSearch(sources(), query, std::nullopt, {}, std::stop_token())
        .value_or(ModuleSearchResult{})
        .system_views;
  };
  ModuleQuery unmapped;
  unmapped.mapped_views = false;
  ModuleQuery relocated;
  relocated.relocated_only = true;
  const SystemViewsNote failed = note({});
  EXPECT_EQ(failed.read, snapshot::SystemViewsRead::kFailed);
  EXPECT_NE(failed.error.find(L"mock"), std::wstring::npos);
  EXPECT_EQ(note(unmapped), SystemViewsNote{});
  EXPECT_EQ(note(relocated), SystemViewsNote{});
}

// A file on a share is checked too: the user asked.
TEST_F(ModuleSearchTest, FilesAreCheckedOnlyWhenTheQueryAsks) {
  ModuleQuery query;
  std::vector<FoundModule> rows = Search(query);
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.front().facts, nullptr);
  EXPECT_EQ(files_opened(), 0);
  query.check = ModuleCheck{};
  rows = Search(query);
  ASSERT_EQ(rows.size(), 1U);
  ASSERT_NE(rows.front().facts, nullptr);
  EXPECT_EQ(enrich::test::SignatureIn(*rows.front().facts).verdict, enrich::Verdict::kVerified);
  query.check = ModuleCheck{.unverified_only = true};
  EXPECT_TRUE(Search(query).empty());
}

}  // namespace
}  // namespace qi::services::detail
