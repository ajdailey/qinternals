#include "module_join.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/native/text.h"

namespace qi::snapshot::detail {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;   // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorNotSupported = 50;  // ERROR_NOT_SUPPORTED
constexpr std::uint16_t kMachineX86 = 0x014C;     // IMAGE_FILE_MACHINE_I386
constexpr std::uint16_t kMachineX64 = 0x8664;     // IMAGE_FILE_MACHINE_AMD64
constexpr std::uint16_t kMachineArm64 = 0xAA64;   // IMAGE_FILE_MACHINE_ARM64
constexpr std::wstring_view kGlobalRoot = L"\\\\?\\GLOBALROOT";

[[nodiscard]] AbsentReason ReasonOfError(const Error& error,
                                         std::optional<bool> protected_process) {
  if (error.kind() == ErrorKind::kWin32 && error.code() == kErrorAccessDenied &&
      protected_process) {
    return AbsentReason{
        .reason = *protected_process ? LoaderReason::kProtected : LoaderReason::kAccessDenied,
        .detail = {}};
  }
  if (error.kind() == ErrorKind::kWin32 && error.code() == kErrorNotSupported) {
    return AbsentReason{.reason = LoaderReason::kUnavailable, .detail = {}};
  }
  return AbsentReason{.reason = LoaderReason::kFailed, .detail = error.ToString()};
}

// The entries of a loader list by base, the first of each; empty when the list failed.
using EntriesByBase = std::map<std::uint64_t, const native::LoaderModule*>;

[[nodiscard]] EntriesByBase ByBase(const Result<native::LoaderModuleList>* list) {
  EntriesByBase entries;
  if (list != nullptr && *list) {
    for (const native::LoaderModule& entry : (*list)->modules) {
      entries.emplace(entry.base, &entry);
    }
  }
  return entries;
}

// The entry at `base`, or null.
[[nodiscard]] const native::LoaderModule* FindEntry(const EntriesByBase& entries,
                                                    std::uint64_t base) {
  const auto found = entries.find(base);
  return found != entries.end() ? found->second : nullptr;
}

[[nodiscard]] LoaderMembership MembershipOf(bool native, bool wow64) noexcept {
  if (native && wow64) {
    return LoaderMembership::kBoth;
  }
  if (native) {
    return LoaderMembership::kNative;
  }
  return wow64 ? LoaderMembership::kWow64 : LoaderMembership::kNone;
}

void SetLoaderFields(ModuleRow& row, const native::LoaderModule& entry) {
  row.loader_path = entry.path;
  row.loader_reason = LoaderReason::kNone;
  row.load_count = entry.load_count;
  row.load_reason = entry.load_reason;
  row.load_time = entry.load_time;
}

}  // namespace

AbsentReason ReasonForAbsent(const native::LoaderLists& lists,
                             std::optional<bool> protected_process) {
  const auto list_reason = [protected_process](const Result<native::LoaderModuleList>& list) {
    if (!list) {
      return ReasonOfError(list.error(), protected_process);
    }
    return AbsentReason{.reason = list->end == native::LoaderListEnd::kComplete
                                      ? LoaderReason::kNotListed
                                      : LoaderReason::kIncomplete,
                        .detail = {}};
  };
  AbsentReason reason = list_reason(lists.native);
  if (reason.reason == LoaderReason::kNotListed && lists.wow64) {
    reason = list_reason(*lists.wow64);
  }
  return reason;
}

bool ImagePathReads::Renamed() const {
  return before && after && !native::EqualsIgnoringCase(*before, *after);
}

std::vector<ModuleRow> JoinModules(const ProcessKey& process,
                                   std::span<const native::MappedRegion> regions,
                                   const native::LoaderLists& lists,
                                   std::optional<bool> protected_process,
                                   const NotExecutableQuery& not_executable,
                                   const ImagePathReads& image_path,
                                   const IdentityQuery& identify) {
  const bool renamed = image_path.Renamed();
  const auto named = [](const Result<std::wstring>& path, const std::wstring& nt_name) {
    return path && !nt_name.empty() && native::EqualsIgnoringCase(nt_name, *path);
  };
  const AbsentReason absent = ReasonForAbsent(lists, protected_process);
  const Result<native::LoaderModuleList>* wow64 = lists.wow64 ? &*lists.wow64 : nullptr;
  std::vector<ModuleRow> rows;
  const EntriesByBase native_entries = ByBase(&lists.native);
  const EntriesByBase wow64_entries = ByBase(wow64);
  std::set<std::uint64_t> joined;
  for (const native::MappedRegion& region : regions) {
    if (region.kind == native::RegionKind::kMapped) {
      if (!region.nt_name.empty()) {
        rows.push_back(ModuleRow{.process = process,
                                 .base = region.base,
                                 .size = region.size,
                                 .kind = ModuleKind::kMapped,
                                 .nt_path = region.nt_name,
                                 .loader_reason = LoaderReason::kNotListed});
      }
      continue;
    }
    ModuleRow row{
        .process = process,
        .base = region.base,
        .size = region.size,
        .kind = ModuleKind::kImage,
        .nt_path = region.nt_name,
        .main_image = !renamed && image_path.before && named(image_path.after, region.nt_name),
        .main_image_unidentified = renamed && (named(image_path.before, region.nt_name) ||
                                               named(image_path.after, region.nt_name))};
    const native::LoaderModule* in_native = FindEntry(native_entries, region.base);
    const native::LoaderModule* in_wow64 = FindEntry(wow64_entries, region.base);
    row.lists = MembershipOf(in_native != nullptr, in_wow64 != nullptr);
    if (const native::LoaderModule* entry = in_native != nullptr ? in_native : in_wow64) {
      SetLoaderFields(row, *entry);
      joined.insert(region.base);
    } else {
      row.loader_reason = absent.reason;
      row.loader_detail = absent.detail;
      row.image_resource = not_executable && not_executable(region.base).value_or(false);
    }
    rows.push_back(std::move(row));
  }
  // Loader entries no allocation holds: a module that came or went between the two walks.
  const auto add_unjoined = [&](const Result<native::LoaderModuleList>* list, bool from_wow64) {
    if (list == nullptr || !*list) {
      return;
    }
    for (const native::LoaderModule& entry : (*list)->modules) {
      if (!joined.insert(entry.base).second) {
        continue;
      }
      ModuleRow row{
          .process = process, .base = entry.base, .size = entry.size, .kind = ModuleKind::kImage};
      const bool other =
          FindEntry(from_wow64 ? native_entries : wow64_entries, entry.base) != nullptr;
      row.lists = from_wow64 ? MembershipOf(other, true) : MembershipOf(true, other);
      SetLoaderFields(row, entry);
      rows.push_back(std::move(row));
    }
  };
  add_unjoined(&lists.native, false);
  add_unjoined(wow64, true);
  if ((image_path.before || image_path.after) &&
      std::ranges::none_of(rows, [](const ModuleRow& row) {
        return row.main_image || row.main_image_unidentified;
      })) {
    // Each file a read names, by identity: after a rename away and back its row has another name.
    std::vector<paths::FileIdentity> files;
    for (const Result<std::wstring>* read : {&image_path.before, &image_path.after}) {
      if (!*read || !identify) {
        continue;
      }
      if (const Result<paths::FileIdentity> file = identify(**read)) {
        files.push_back(*file);
      }
    }
    const auto of_a_file = [&](const ModuleRow& row) {
      if (files.empty() || row.nt_path.empty()) {
        return false;
      }
      const Result<paths::FileIdentity> mapped = identify(row.nt_path);
      return mapped && std::ranges::any_of(files, [&mapped](const paths::FileIdentity& file) {
               return mapped->SameFile(file);
             });
    };
    for (ModuleRow& row : rows) {
      row.main_image_unidentified =
          row.main_image_unidentified ||
          (row.kind == ModuleKind::kImage &&
           ((lists.image_base && row.base == *lists.image_base) || of_a_file(row)));
    }
  }
  std::ranges::sort(rows, {}, &ModuleRow::base);
  return rows;
}

std::vector<ModuleRow> DriverRows(const ProcessKey& system,
                                  std::span<const native::KernelDriver> drivers) {
  std::vector<ModuleRow> rows;
  rows.reserve(drivers.size());
  for (const native::KernelDriver& driver : drivers) {
    rows.push_back(ModuleRow{.process = system,
                             .base = driver.base,
                             .kind = ModuleKind::kImage,
                             .nt_path = driver.path,
                             .loader_reason = LoaderReason::kNotListed});
  }
  std::ranges::stable_sort(rows, {}, &ModuleRow::base);
  return rows;
}

std::wstring HeaderPath(const ModuleRow& row) {
  if (row.kind != ModuleKind::kImage) {
    return {};
  }
  if (row.nt_path.starts_with(L'\\')) {
    return std::wstring(kGlobalRoot) + row.nt_path;
  }
  return row.loader_path;
}

void ApplyImageHeaders(ModuleRow& row, const std::optional<pe::ImageHeaders>& headers,
                       bool size_from_file) {
  if (!headers) {
    if (row.lists == LoaderMembership::kWow64) {
      row.architecture = ModuleArchitecture::kX86;
    }
    return;
  }
  row.preferred_base = headers->image_base;
  switch (headers->machine) {
    case kMachineX86:
      row.architecture = ModuleArchitecture::kX86;
      break;
    case kMachineX64:
      row.architecture = ModuleArchitecture::kX64;
      break;
    case kMachineArm64:
      row.architecture = ModuleArchitecture::kArm64;
      break;
    default:
      row.architecture = ModuleArchitecture::kOther;
      break;
  }
  if (size_from_file) {
    row.size = headers->size_of_image;
  }
  if (row.base == 0) {
    row.relocation = Relocation::kUnknown;
  } else if (row.base == headers->image_base) {
    row.relocation = Relocation::kNone;
  } else {
    row.relocation = headers->dynamic_base() ? Relocation::kAslr : Relocation::kForced;
  }
}

}  // namespace qi::snapshot::detail
