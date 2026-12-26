#include "qi/snapshot/module_snapshotter.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "header_cache.h"
#include "module_join.h"
#include "probe_choice.h"
#include "qi/common/log_sink.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/etw/session_backend.h"
#include "qi/native/elevation.h"
#include "qi/native/files.h"
#include "qi/native/open_file.h"
#include "qi/native/processes.h"
#include "qi/native/system_calls.h"
#include "qi/native/text.h"
#include "qi/paths/file_identity.h"
#include "qi/paths/share.h"
#include "qi/pe/pe_image.h"
#include "row_bytes.h"

namespace qi::snapshot {
namespace {

constexpr std::wstring_view kComponent = L"snapshot";
constexpr std::size_t kSourceCount = 7;  // The members of ModuleSources.
// The DOS, file and optional headers and a full section table fit in 8 KiB.
constexpr std::uint64_t kHeaderBytes = std::uint64_t{8} << 10U;

[[nodiscard]] Error Canceled() {
  return Error::Win32(kErrorCancelled, L"module snapshot canceled");
}

[[nodiscard]] bool InScope(const ModuleScope& scope, const ProcessRow& row) {
  return (!scope.pid || *scope.pid == row.key.pid) &&
         (scope.process.empty() ||
          (row.name.size() >= scope.process.size() &&
           native::EqualsIgnoringCase(std::wstring_view(row.name).substr(0, scope.process.size()),
                                      scope.process)));
}

// `sources` after a check that every source is set.
[[nodiscard]] ModuleSources& Checked(ModuleSources& sources) {
  const std::array<std::pair<bool, const char*>, kSourceCount> set{
      {{sources.processes != nullptr, "processes"},
       {sources.opener != nullptr, "opener"},
       {sources.loader != nullptr, "loader"},
       {sources.image_flags != nullptr, "image_flags"},
       {sources.drivers != nullptr, "drivers"},
       {sources.headers != nullptr, "headers"},
       {sources.system_views != nullptr, "system_views"}}};
  for (const auto& [present, name] : set) {
    if (!present) {
      throw std::invalid_argument(std::string("ModuleSources::") + name + " is null");
    }
  }
  return sources;
}

// Whether no view of `views` has a name; true without a view: System has some on every build
// measured (20348, 26100, 26300).
[[nodiscard]] bool NoneNamed(const std::vector<etw::MappedView>& views) {
  return std::ranges::all_of(views,
                             [](const etw::MappedView& view) { return view.nt_path.empty(); });
}

// System's named user-mode views: mapped views, in no loader list. A view the rundown names no
// file for is left out, as a nameless view is for every process, and counted in `process`'s
// unnamed_views. Sets its `views` when the read was not Complete or named none of them; the
// rows stand.
[[nodiscard]] Result<std::vector<ModuleRow>> SystemViewRows(ModuleProcess& process,
                                                            SystemViews& source,
                                                            std::chrono::milliseconds reuse,
                                                            const std::stop_token& stop) {
  Result<etw::RundownViews> read = source.Read(stop, reuse);
  if (!read) {
    return std::unexpected(read.error());
  }
  if (!read->counts.Complete()) {
    process.views = SystemViewsRead::kIncomplete;
  } else if (NoneNamed(read->views)) {
    process.views = SystemViewsRead::kNoneNamed;
  }
  std::vector<ModuleRow> rows;
  for (etw::MappedView& view : read->views) {
    if (view.nt_path.empty()) {
      ++process.unnamed_views;
      continue;
    }
    ModuleRow row;
    row.process = process.key;
    row.base = view.base;
    row.size = view.size;
    row.kind = ModuleKind::kMapped;
    row.nt_path = std::move(view.nt_path);
    row.loader_reason = LoaderReason::kNotListed;
    rows.push_back(std::move(row));
  }
  return rows;
}

constexpr const wchar_t* kCutShort = L"it maps too many files: only some are listed";

// The rows of one process other than System, from its region walk on `handle` (a HANDLE with
// PROCESS_QUERY_LIMITED_INFORMATION), or the region walk's failure. `protection` is nullopt when
// the protection level is unknown. The image path is read before and after the walk; a rename in
// between takes the walk once more (detail::ImagePathReads).
[[nodiscard]] Result<std::vector<ModuleRow>> ProcessRows(ModuleProcess& process,
                                                         std::optional<bool> protection,
                                                         void* handle, const ModuleSources& sources,
                                                         const std::stop_token& stop) {
  constexpr int kTries = 2;
  for (int attempt = 1;; ++attempt) {
    detail::ImagePathReads image_path{.before = native::QueryNtImagePath(handle), .after = {}};
    const Result<native::MappedRegionList> regions = native::ReadMappedRegions(handle, stop);
    if (!regions) {
      return std::unexpected(regions.error());
    }
    const native::LoaderLists lists = sources.loader->Read(process.key.pid, stop);
    image_path.after = native::QueryNtImagePath(handle);
    if (image_path.Renamed() && attempt < kTries) {
      continue;
    }
    if (regions->cut) {
      process.failure = kCutShort;
    }
    return detail::JoinModules(
        process.key, regions->regions, lists, protection,
        [&sources, handle, &stop](std::uint64_t base) -> std::optional<bool> {
          if (stop.stop_requested()) {
            return std::nullopt;
          }
          Result<bool> flag = sources.image_flags->NotExecutable(handle, base);
          return flag ? std::optional<bool>(*flag) : std::nullopt;
        },
        image_path,
        [&stop](const std::wstring& nt_path) -> Result<paths::FileIdentity> {
          if (stop.stop_requested()) {
            return std::unexpected(Canceled());
          }
          // A file on a share, which a process can map from a server of its choice, is not opened.
          if (paths::OnShare(nt_path)) {
            return std::unexpected(Error::Win32(kErrorNotSupported, L"a file on a share"));
          }
          return paths::Identify(std::wstring(LR"(\\?\GLOBALROOT)") + nt_path);
        });
  }
}

constexpr const wchar_t* kSnapshotFull =
    L"not listed: the modules of the other processes take 1 GiB of memory";

}  // namespace

native::LoaderLists PebLoaderWalk::Read(std::uint32_t pid, const std::stop_token& stop) {
  Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(pid, native::ProcessAccess::kQueryLimitedAndVmRead);
  if (!handle) {
    return native::LoaderLists{.native = std::unexpected(handle.error()), .wow64 = std::nullopt};
  }
  const auto failed = [](const Error& error) {
    return native::LoaderLists{.native = std::unexpected(error), .wow64 = std::nullopt};
  };
  const Result<native::ProcessTimes> times = handle->Times();
  if (!times) {
    return failed(times.error());
  }
  native::LoaderLists lists = failed(Error::Win32(kErrorNotSupported, L"loader lists"));
  const Result<void> run = reads_->Run(
      ProcessKey{.pid = pid, .create_time = times->create},
      [&lists, &handle, &stop](const native::SystemCalls& calls) {
        lists = native::ReadLoaderLists(*handle, calls, stop);
      },
      stop);
  return run ? std::move(lists) : failed(run.error());
}

native::LoaderLists RegionOnlyLoaderWalk::Read(std::uint32_t /*pid*/,
                                               const std::stop_token& /*stop*/) {
  return native::LoaderLists{
      .native = std::unexpected(detail::Unavailable(L"loader walk", reason_)),
      .wow64 = std::nullopt};
}

Result<bool> NtImageFlags::NotExecutable(void* process, std::uint64_t base) {
  return native::QueryImageNotExecutable(process, base);
}

Result<bool> UnavailableImageFlags::NotExecutable(void* /*process*/, std::uint64_t /*base*/) {
  return std::unexpected(detail::Unavailable(L"image flags", reason_));
}

std::unique_ptr<LoaderWalk> ChooseLoaderWalk(const native::ProbeReport& report,
                                             std::shared_ptr<workers::ProcessReads> reads) {
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kPebLoader64Probe)) {
    return std::make_unique<RegionOnlyLoaderWalk>(std::move(*reason));
  }
  return std::make_unique<PebLoaderWalk>(std::move(reads));
}

std::unique_ptr<ImageFlags> ChooseImageFlags(const native::ProbeReport& report) {
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kImageInformationProbe)) {
    return std::make_unique<UnavailableImageFlags>(std::move(*reason));
  }
  return std::make_unique<NtImageFlags>();
}

RundownSystemViews::RundownSystemViews(workers::Workers& workers, LogSink& log)
    : RundownSystemViews(
          etw::MakeMapFileRundownRun(workers, log, etw::MakeSystemSessionBackend(), kSystemPid),
          log) {}

RundownSystemViews::RundownSystemViews(etw::MapFileRundown::Run run, LogSink& log)
    : rundown_(std::move(run)), log_(&log) {}

Result<etw::RundownViews> RundownSystemViews::Read(const std::stop_token& stop,
                                                   std::chrono::milliseconds reuse) {
  Result<etw::RundownViews> read = rundown_.Views(stop, reuse);
  if (!read) {
    return std::unexpected(read.error());
  }
  std::erase_if(read->views, [](const etw::MappedView& view) { return view.pid != kSystemPid; });
  // The rundown logs its own WARN for a run that is not Complete.
  if (read->counts.Complete() && NoneNamed(read->views) && !none_named_logged_.exchange(true)) {
    log_->Write(LogLevel::kWarn, kComponent,
                std::format(L"none of System's {} views named: {}", read->views.size(),
                            etw::ToText(read->counts)));
  }
  return read;
}

Result<etw::RundownViews> UnavailableSystemViews::Read(const std::stop_token& /*stop*/,
                                                       std::chrono::milliseconds /*reuse*/) {
  return std::unexpected(detail::Unavailable(L"System's views", reason_));
}

std::unique_ptr<SystemViews> ChooseSystemViews(workers::Workers& workers, LogSink& log) {
  const Result<native::Elevation> elevation = native::QueryElevation();
  if (!elevation || !elevation->elevated) {
    return std::make_unique<UnavailableSystemViews>(
        L"administrator rights needed for the map-file rundown");
  }
  return std::make_unique<RundownSystemViews>(workers, log);
}

Result<pe::ImageHeaders> FileHeaderReader::Read(const std::wstring& path) {
  const Result<native::OpenFile> file = native::OpenFile::Open(path);
  if (!file) {
    return std::unexpected(file.error());
  }
  if (!paths::OnShare(path)) {
    // A link in the path can lead to a share. The NT name does for a volume without a DOS name.
    const Result<std::wstring> reached =
        file->FinalPath().or_else([&file](const Error& /*error*/) { return file->FinalNtPath(); });
    if (!reached || paths::OnShare(*reached)) {
      return std::unexpected(reached ? Error::Win32(kErrorNotSupported, L"a link to a share")
                                     : reached.error());
    }
  }
  const Result<std::vector<std::byte>> bytes = file->Read({.offset = 0, .count = kHeaderBytes});
  return bytes ? pe::ParseHeaders(*bytes) : std::unexpected(bytes.error());
}

ModuleSnapshotter::ModuleSnapshotter(ModuleSources sources)
    : handles_(std::move(Checked(sources).opener)), sources_(std::move(sources)) {}

Result<std::shared_ptr<const ModuleSnapshot>> ModuleSnapshotter::TakeModules(
    const ModuleScope& scope, const std::stop_token& stop) {
  Result<RawProcesses> raw = sources_.processes->Take(handles_);
  if (!raw) {
    return std::unexpected(raw.error());
  }
  auto snapshot = std::make_shared<ModuleSnapshot>();
  snapshot->taken = std::chrono::system_clock::now();
  std::vector<ProcessKey> live;
  live.reserve(raw->rows.size());
  for (ProcessRow& row : raw->rows) {
    live.push_back(row.key);
    if (row.key.pid != kIdlePid && InScope(scope, row)) {
      snapshot->processes.push_back(ModuleProcess{.key = row.key,
                                                  .name = std::move(row.name),
                                                  .protected_process = false,
                                                  .failure = {},
                                                  .drivers_withheld = false,
                                                  .views = SystemViewsRead::kRead,
                                                  .views_failure = {},
                                                  .unnamed_views = 0});
    }
  }
  std::ranges::sort(live);
  handles_.Retain(live);
  // A PID listed twice (a process that exited and one that took its PID) keeps its newest entry.
  std::ranges::sort(snapshot->processes, [](const ModuleProcess& a, const ModuleProcess& b) {
    return a.key.pid != b.key.pid ? a.key.pid < b.key.pid : a.key.create_time > b.key.create_time;
  });
  const auto duplicates = std::ranges::unique(snapshot->processes, {},
                                              [](const ModuleProcess& p) { return p.key.pid; });
  snapshot->processes.erase(duplicates.begin(), duplicates.end());
  detail::RowBytes bytes;
  detail::HeaderCache headers(*sources_.headers, scope.share_headers);
  for (ModuleProcess& process : snapshot->processes) {
    if (stop.stop_requested()) {
      return std::unexpected(Canceled());
    }
    std::vector<ModuleRow> rows;
    const bool system = process.key.pid == kSystemPid;
    if (system) {
      process.protected_process = true;
      Result<std::vector<ModuleRow>> views =
          SystemViewRows(process, *sources_.system_views, scope.views_reuse, stop);
      if (!views) {
        if (stop.stop_requested()) {
          return std::unexpected(Canceled());
        }
        process.views = SystemViewsRead::kFailed;
        process.views_failure = views.error().ToString();
      }
      Result<std::vector<native::KernelDriver>> drivers = sources_.drivers->Read();
      if (!drivers) {
        process.failure = drivers.error().ToString();
        process.drivers_withheld = drivers.error().kind() == ErrorKind::kWin32 &&
                                   drivers.error().code() == native::kErrorPrivilegeNotHeld;
        continue;
      }
      rows = detail::DriverRows(process.key, *drivers);
      if (views) {
        std::ranges::move(*views, std::back_inserter(rows));
        std::ranges::stable_sort(rows, {}, &ModuleRow::base);
      }
    } else {
      // The cache checks the open against the listed create time.
      Result<std::shared_ptr<OpenedProcess>> opened =
          handles_.Get(process.key, native::ProcessAccess::kQueryLimited);
      if (!opened) {
        process.failure = opened.error().ToString();
        continue;
      }
      const Result<native::ProtectionLevel> level = (*opened)->Protection();
      const std::optional<bool> protection =
          level ? std::optional<bool>(*level != native::ProtectionLevel::kNone) : std::nullopt;
      process.protected_process = protection.value_or(false);
      Result<std::vector<ModuleRow>> found =
          ProcessRows(process, protection, (*opened)->handle(), sources_, stop);
      if (!found) {
        if (stop.stop_requested()) {
          return std::unexpected(Canceled());
        }
        process.failure = found.error().ToString();
        continue;
      }
      rows = *std::move(found);
    }
    if (!bytes.Add(rows)) {
      process.failure = kSnapshotFull;
      continue;
    }
    for (ModuleRow& row : rows) {
      if (row.kind == ModuleKind::kImage) {
        detail::ApplyImageHeaders(row, headers.Get(row), system);
      }
      snapshot->rows.push_back(std::move(row));
    }
  }
  return std::shared_ptr<const ModuleSnapshot>(std::move(snapshot));
}

}  // namespace qi::snapshot
