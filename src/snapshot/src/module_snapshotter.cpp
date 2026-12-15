#include "qi/snapshot/module_snapshotter.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "module_join.h"
#include "probe_choice.h"
#include "qi/native/files.h"
#include "qi/native/text.h"
#include "qi/pe/pe_image.h"

namespace qi::snapshot {
namespace {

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

// The headers of each image file a snapshot reads, keyed by path without case.
class HeaderCache {
 public:
  [[nodiscard]] const std::optional<pe::ImageHeaders>& Get(const std::wstring& path) {
    const auto found = headers_.find(path);
    if (found != headers_.end()) {
      return found->second;
    }
    std::optional<pe::ImageHeaders> headers;
    if (!path.empty()) {
      if (Result<std::vector<std::byte>> bytes = native::ReadFileHead(path, kHeaderBytes)) {
        if (Result<pe::ImageHeaders> parsed = pe::ParseHeaders(*bytes)) {
          headers = *std::move(parsed);
        }
      }
    }
    return headers_.emplace(path, std::move(headers)).first->second;
  }

 private:
  struct IgnoringCase {
    [[nodiscard]] bool operator()(const std::wstring& left, const std::wstring& right) const {
      return native::CompareIgnoringCase(left, right) < 0;
    }
  };
  std::map<std::wstring, std::optional<pe::ImageHeaders>, IgnoringCase> headers_;
};

// The rows of one process other than System, from its region walk on `handle` (a HANDLE with
// PROCESS_QUERY_LIMITED_INFORMATION), or the region walk's failure. `protection` is nullopt when
// the protection level is unknown.
[[nodiscard]] Result<std::vector<ModuleRow>> ProcessRows(const ModuleProcess& process,
                                                         std::optional<bool> protection,
                                                         void* handle, const ModuleSources& sources,
                                                         const std::stop_token& stop) {
  Result<std::vector<native::MappedRegion>> regions = native::ReadMappedRegions(handle, stop);
  if (!regions) {
    return std::unexpected(regions.error());
  }
  const native::LoaderLists lists = sources.loader->Read(process.key.pid);
  std::vector<ModuleRow> rows =
      detail::JoinModules(process.key, *regions, lists, protection,
                          [&sources, handle](std::uint64_t base) -> std::optional<bool> {
                            Result<bool> flag = sources.image_flags->NotExecutable(handle, base);
                            return flag ? std::optional<bool>(*flag) : std::nullopt;
                          });
  if (process.protected_process) {
    if (Result<std::vector<ModuleRow>> extra = sources.protected_modules->Read(process.key)) {
      for (ModuleRow& row : *extra) {
        if (std::ranges::find(rows, row.base, &ModuleRow::base) == rows.end()) {
          rows.push_back(std::move(row));
        }
      }
      std::ranges::sort(rows, {}, &ModuleRow::base);
    }
  }
  return rows;
}

}  // namespace

native::LoaderLists PebLoaderWalk::Read(std::uint32_t pid) {
  Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(pid, native::ProcessAccess::kQueryLimitedAndVmRead);
  if (!handle) {
    return native::LoaderLists{.native = std::unexpected(handle.error()), .wow64 = std::nullopt};
  }
  return native::ReadLoaderLists(*handle);
}

native::LoaderLists RegionOnlyLoaderWalk::Read(std::uint32_t /*pid*/) {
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

Result<std::vector<ModuleRow>> UnavailableProtectedModules::Read(const ProcessKey& /*process*/) {
  return std::unexpected(Error::Win32(
      kErrorNotSupported, L"protected-process modules: no source without PROCESS_VM_READ"));
}

std::unique_ptr<LoaderWalk> ChooseLoaderWalk(const native::ProbeReport& report) {
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kPebLoader64Probe)) {
    return std::make_unique<RegionOnlyLoaderWalk>(std::move(*reason));
  }
  return std::make_unique<PebLoaderWalk>();
}

std::unique_ptr<ImageFlags> ChooseImageFlags(const native::ProbeReport& report) {
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kImageInformationProbe)) {
    return std::make_unique<UnavailableImageFlags>(std::move(*reason));
  }
  return std::make_unique<NtImageFlags>();
}

ModuleSnapshotter::ModuleSnapshotter(ModuleSources sources)
    : handles_(std::move(sources.opener)), sources_(std::move(sources)) {}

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
                                                  .drivers_withheld = false});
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
  HeaderCache headers;
  for (ModuleProcess& process : snapshot->processes) {
    if (stop.stop_requested()) {
      return std::unexpected(Canceled());
    }
    std::vector<ModuleRow> rows;
    const bool system = process.key.pid == kSystemPid;
    if (system) {
      process.protected_process = true;
      Result<std::vector<native::KernelDriver>> drivers = sources_.drivers->Read();
      if (!drivers) {
        process.failure = drivers.error().ToString();
        process.drivers_withheld = drivers.error().kind() == ErrorKind::kWin32 &&
                                   drivers.error().code() == native::kErrorPrivilegeNotHeld;
        continue;
      }
      rows = detail::DriverRows(process.key, *drivers);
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
    for (ModuleRow& row : rows) {
      if (row.kind == ModuleKind::kImage) {
        detail::ApplyImageHeaders(row, headers.Get(detail::HeaderPath(row)), system);
      }
      snapshot->rows.push_back(std::move(row));
    }
  }
  return std::shared_ptr<const ModuleSnapshot>(std::move(snapshot));
}

}  // namespace qi::snapshot
