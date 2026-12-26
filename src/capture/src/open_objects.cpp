#include "qi/capture/open_objects.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/expected.h"
#include "qi/names/name_resolver.h"
#include "qi/names/name_sources.h"
#include "qi/names/type_table.h"
#include "qi/native/elevation.h"
#include "qi/native/probes.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/terminable.h"

namespace qi::capture {
namespace {

class SystemOpenObjects final : public OpenObjectSource {
 public:
  SystemOpenObjects(workers::TerminableWorker& names_worker, native::ProbeReport report,
                    LogSink& log)
      : names_worker_(&names_worker), report_(std::move(report)), log_(&log) {}

  OpenObjects Read(const std::stop_token& stop) override {
    OpenObjects open;
    const Result<native::Elevation> elevation = native::QueryElevation();
    if (!elevation || !elevation->elevated) {
      open.incomplete = L"administrator rights needed: the handle table withholds object addresses";
      return open;
    }
    snapshot::HandleSnapshotter snapshotter(snapshot::ChooseHandleTable(report_),
                                            snapshot::ChooseProcessList(report_, *log_),
                                            std::make_unique<snapshot::NativeProcessOpener>());
    const Result<std::shared_ptr<const snapshot::HandleSnapshot>> taken = snapshotter.Take(stop);
    snapshotter.ReleaseHandles();
    if (!taken) {
      open.incomplete = taken.error().ToString();
      return open;
    }
    const snapshot::HandleSnapshot& table = **taken;
    names::NameResolver resolver(
        names::ChooseNameSources(report_, *names_worker_, kOpenObjectNameWait),
        [&table](std::uint32_t pid) {
          const snapshot::HandleProcess* process = snapshot::FindHandleProcess(table, pid);
          return process != nullptr ? process->name : std::wstring();
        },
        [](const native::UserSid& /*sid*/, const std::stop_token& /*stop*/) {
          return std::optional<std::wstring>();
        });
    std::map<std::uint64_t, std::wstring> files;
    std::map<std::uint64_t, std::wstring> keys;
    const auto deadline = std::chrono::steady_clock::now() + kOpenObjectsBound;
    for (const snapshot::HandleRow& row : table.rows) {
      const std::wstring_view type = resolver.types().Name(row.type_index);
      const bool file = type == names::kFileType;
      if ((!file && type != names::kKeyType) || row.object == 0) {
        continue;
      }
      ++open.handles;
      std::map<std::uint64_t, std::wstring>& names = file ? files : keys;
      if (names.contains(row.object) || !open.incomplete.empty()) {
        continue;
      }
      if (stop.stop_requested()) {
        open.incomplete = L"stopped";
        continue;
      }
      if (files.size() + keys.size() >= kMaxOpenObjects) {
        open.incomplete = std::format(L"cut at {} objects", kMaxOpenObjects);
        continue;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        open.incomplete = std::format(L"cut at {} s", kOpenObjectsBound.count());
        continue;
      }
      names::HandleName name = resolver.Resolve({.process = row.process,
                                                 .listed = row.listed,
                                                 .handle = row.handle,
                                                 .type_index = row.type_index},
                                                stop);
      open.given_up += name.reason == names::NameReason::kPendingIo ? 1U : 0U;
      if (name.reason == names::NameReason::kNone && !name.name.empty()) {
        names.emplace(row.object, std::move(name.name));
      }
    }
    for (auto& [object, name] : files) {
      open.files.push_back({.object = object, .name = std::move(name)});
    }
    for (auto& [object, name] : keys) {
      open.keys.push_back({.object = object, .name = std::move(name)});
    }
    return open;
  }

 private:
  workers::TerminableWorker* names_worker_;
  native::ProbeReport report_;
  LogSink* log_;
};

}  // namespace

const std::wstring* FindOpenObject(const std::vector<OpenObject>& objects, std::uint64_t object) {
  const auto found = std::ranges::lower_bound(objects, object, {}, &OpenObject::object);
  return found != objects.end() && found->object == object ? &found->name : nullptr;
}

std::unique_ptr<OpenObjectSource> MakeSystemOpenObjects(workers::TerminableWorker& names_worker,
                                                        native::ProbeReport report, LogSink& log) {
  return std::make_unique<SystemOpenObjects>(names_worker, std::move(report), log);
}

}  // namespace qi::capture
