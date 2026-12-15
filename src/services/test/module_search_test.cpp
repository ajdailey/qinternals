// RunModuleSearch over fake sources: which queries read the image headers of a file on a share.

#include "module_search.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/modules.h"
#include "qi/paths/path_map.h"
#include "qi/pe/pe_image.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"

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

TEST(ModuleSearchTest, HeadersOnAShareAreReadOnlyWhenTheQueryAsks) {
  const auto paths = std::make_shared<std::vector<std::wstring>>();
  ModuleSearchSources sources(
      {.processes = std::make_unique<SystemOnly>(),
       .opener = std::make_unique<snapshot::NativeProcessOpener>(),
       .loader = std::make_unique<snapshot::RegionOnlyLoaderWalk>(L"mock"),
       .image_flags = std::make_unique<snapshot::UnavailableImageFlags>(L"mock"),
       .drivers = std::make_unique<OneDriver>(),
       .headers = std::make_unique<RecordingReader>(paths)},
      std::make_unique<paths::SystemDeviceSource>());
  const auto relocation = [&sources](const ModuleQuery& query) {
    const Result<ModuleSearchResult> result =
        RunModuleSearch(sources, query, std::nullopt, std::stop_token());
    return result && result->rows->size() == 1U
               ? std::optional(result->rows->front().row.relocation)
               : std::nullopt;
  };
  ModuleQuery query;
  EXPECT_EQ(relocation(query), snapshot::Relocation::kUnknown);
  EXPECT_TRUE(paths->empty());
  query.share_headers = true;
  EXPECT_EQ(relocation(query), snapshot::Relocation::kNone);
  EXPECT_EQ(*paths, std::vector<std::wstring>{std::wstring(L"\\\\?\\GLOBALROOT") + kOnShare});
}

}  // namespace
}  // namespace qi::services::detail
