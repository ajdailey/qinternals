#include "qi/capture/open_objects.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "own_handles.h"
#include "qi/common/expected.h"
#include "qi/names/name_resolver.h"
#include "qi/names/name_sources.h"
#include "qi/names/type_table.h"
#include "qi/native/elevation.h"
#include "qi/native/handles.h"
#include "qi/native/performance_clock.h"
#include "qi/native/probes.h"
#include "qi/native/system_info.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/terminable.h"

namespace qi::capture {
namespace {

constexpr std::wstring_view kNotElevated =
    L"administrator rights needed: the handle table withholds object addresses";

// Why a read takes no more names; empty while it does. One read's.
class ReadBounds {
 public:
  explicit ReadBounds(const std::stop_token& stop) : stop_(&stop) {}

  [[nodiscard]] std::wstring Reached(std::size_t named) const {
    if (stop_->stop_requested()) {
      return L"stopped";
    }
    if (named >= kMaxOpenObjects) {
      return std::format(L"cut at {} objects", kMaxOpenObjects);
    }
    if (std::chrono::steady_clock::now() >= deadline_) {
      return std::format(L"cut at {} s", kOpenObjectsBound.count());
    }
    return {};
  }

 private:
  const std::stop_token* stop_;
  std::chrono::steady_clock::time_point deadline_ =
      std::chrono::steady_clock::now() + kOpenObjectsBound;
};

[[nodiscard]] names::HandleRef RefOf(const snapshot::HandleRow& row) {
  return {.process = row.process,
          .listed = row.listed,
          .handle = row.handle,
          .type_index = row.type_index};
}

class SystemOpenObjects final : public OpenObjectSource {
 public:
  SystemOpenObjects(workers::TerminableWorker& names_worker, native::ProbeReport report,
                    LogSink& log)
      : names_worker_(&names_worker), report_(std::move(report)), log_(&log) {}

  OpenObjects ReadFiles(const std::stop_token& stop) override {
    OpenObjects open;
    const auto taken = TakeTable(stop, open.incomplete);
    if (!taken) {
      return open;
    }
    names::NameResolver resolver = ResolverOf(*taken);
    std::map<std::uint64_t, std::wstring> files;
    const ReadBounds bounds(stop);
    for (const snapshot::HandleRow& row : taken->rows) {
      if (row.object == 0 || resolver.types().Name(row.type_index) != names::kFileType) {
        continue;
      }
      ++open.handles;
      if (files.contains(row.object) || !open.incomplete.empty()) {
        continue;
      }
      open.incomplete = bounds.Reached(files.size());
      if (!open.incomplete.empty()) {
        continue;
      }
      names::HandleName name = resolver.Resolve(RefOf(row), stop);
      open.given_up += name.reason == names::NameReason::kPendingIo ? 1U : 0U;
      if (name.reason == names::NameReason::kNone && !name.name.empty()) {
        files.emplace(row.object, std::move(name.name));
      }
    }
    for (auto& [object, name] : files) {
      open.files.push_back({.object = object, .name = std::move(name)});
    }
    return open;
  }

  OpenKeys ReadKeys(const std::stop_token& stop) override {
    OpenKeys open;
    NameKeys(open, stop);
    open.end = native::PerformanceCounterNow();
    return open;
  }

 private:
  // The handle table with its processes; null, with the reason in `failed`, when it has none.
  [[nodiscard]] std::shared_ptr<const snapshot::HandleSnapshot> TakeTable(
      const std::stop_token& stop, std::wstring& failed) const {
    const Result<native::Elevation> elevation = native::QueryElevation();
    if (!elevation || !elevation->elevated) {
      failed = kNotElevated;
      return nullptr;
    }
    native::ProbeReport report = report_;  // The choice adds to it, and two reads can run at once.
    snapshot::HandleSnapshotter snapshotter(snapshot::ChooseHandleTable(report),
                                            snapshot::ChooseProcessList(report, *log_),
                                            std::make_unique<snapshot::NativeProcessOpener>());
    Result<std::shared_ptr<const snapshot::HandleSnapshot>> taken = snapshotter.Take(stop);
    snapshotter.ReleaseHandles();
    if (!taken) {
      failed = taken.error().ToString();
      return nullptr;
    }
    return *std::move(taken);
  }

  [[nodiscard]] names::NameResolver ResolverOf(const snapshot::HandleSnapshot& table) const {
    return {names::ChooseNameSources(report_, *names_worker_, kOpenObjectNameWait),
            [&table](std::uint32_t pid) {
              const snapshot::HandleProcess* process = snapshot::FindHandleProcess(table, pid);
              return process != nullptr ? process->name : std::wstring();
            },
            [](const native::UserSid& /*sid*/, const std::stop_token& /*stop*/) {
              return std::optional<std::wstring>();
            }};
  }

  // Returns once the duplicates are closed.
  void NameKeys(OpenKeys& open, const std::stop_token& stop) const {
    const auto taken = TakeTable(stop, open.incomplete);
    if (!taken) {
      return;
    }
    names::NameResolver resolver = ResolverOf(*taken);
    std::vector<native::DuplicatedHandle> held;
    std::vector<detail::OwnHandle> own;
    std::set<std::uint64_t> seen;
    std::map<std::uint64_t, std::size_t> refused;  // Handles by object.
    const ReadBounds bounds(stop);
    for (const snapshot::HandleRow& row : taken->rows) {
      if (row.object == 0 || resolver.types().Name(row.type_index) != names::kKeyType ||
          seen.contains(row.object)) {
        continue;
      }
      open.incomplete = bounds.Reached(held.size());
      if (!open.incomplete.empty()) {
        break;
      }
      names::HeldName named = resolver.ResolveHeld(RefOf(row), stop);
      if (named.handle && named.name.reason == names::NameReason::kNone &&
          !named.name.name.empty()) {
        seen.insert(row.object);
        refused.erase(row.object);
        own.push_back({.value = std::bit_cast<std::uintptr_t>(named.handle->get()),
                       .name = std::move(named.name.name)});
        held.push_back(*std::move(named.handle));
      } else {
        ++refused[row.object];
      }
    }
    for (const auto& [object, handles] : refused) {
      open.refused += handles;
    }
    // A name counts for the address its own duplicate has now, not for the one listed before it.
    open.time = native::PerformanceCounterNow();
    const Result<native::SystemHandleList> now = snapshot::ChooseHandleTable(report_)->Read();
    if (!now) {
      open.incomplete = now.error().ToString();
      return;
    }
    open.keys = detail::ObjectsOf(std::move(own), now->handles, native::CurrentProcessId());
  }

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
