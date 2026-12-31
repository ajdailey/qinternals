#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/native/values.h"

namespace qi::snapshot {

enum class ModuleKind : std::uint8_t {
  kImage,   // An image mapping: a loaded module, or an image mapped without the loader.
  kMapped,  // A mapped view of a data file.
};
inline constexpr std::size_t kModuleKindCount = 2;

// How an image's base relates to the preferred base in its file (IMAGE_OPTIONAL_HEADER.ImageBase).
enum class Relocation : std::uint8_t {
  kUnknown,  // The file's headers were not read, or the base is withheld (0).
  kNone,     // Loaded at its preferred base.
  kAslr,     // Moved, and the file allows it (IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE).
  // Moved although the file does not allow it: its preferred range was taken, the system
  // relocates it anyway (kernel drivers), or mandatory ASLR (ForceRelocateImages) is on.
  kForced,
};
inline constexpr std::size_t kRelocationCount = 4;

// The machine of an image file (IMAGE_FILE_HEADER.Machine). An ARM64EC image carries the x64
// machine and reads kX64.
enum class ModuleArchitecture : std::uint8_t { kUnknown, kX86, kX64, kArm64, kOther };
inline constexpr std::size_t kModuleArchitectureCount = 5;

// The loader lists that hold an image.
enum class LoaderMembership : std::uint8_t {
  kNone,    // In neither: an image-resource mapping, an unlinked module, or a mapped view.
  kNative,  // The native PEB's list.
  kWow64,   // The PEB32's list of a WOW64 process.
  kBoth,    // Both lists of a WOW64 process (the executable, for one).
};
inline constexpr std::size_t kLoaderMembershipCount = 4;

// Why a row's loader fields (load count, load reason, load time) are empty.
enum class LoaderReason : std::uint8_t {
  kNone,          // Read: the fields hold the loader's values.
  kNotListed,     // The loader lists were read whole and do not hold the row.
  kProtected,     // A protected process refuses PROCESS_VM_READ.
  kAccessDenied,  // Another process that refuses PROCESS_VM_READ.
  kUnavailable,   // No loader layout on this Windows build.
  kIncomplete,    // A list read stopped early (a cycle, or a list that kept changing).
  kFailed,        // Another failure; `loader_detail` holds it.
};
inline constexpr std::size_t kLoaderReasonCount = 7;

// The load count of a module the loader never unloads.
inline constexpr std::uint32_t kPinnedLoadCount = 0xFFFFFFFF;

// One image or mapped view of a process, or one kernel driver of the System process.
struct ModuleRow {
  ProcessKey process{};
  std::uint64_t base = 0;  // 0 for a kernel driver whose base the system withholds.
  std::uint64_t size = 0;
  ModuleKind kind = ModuleKind::kImage;
  // The NT device path (GetMappedFileNameW, or a driver's path as the system names it); empty
  // for a row found only in a loader list.
  std::wstring nt_path{};
  std::wstring loader_path{};  // The loader entry's FullDllName; empty outside the loader lists.
  // An image mapped not executable and in no loader list: LOAD_LIBRARY_AS_IMAGE_RESOURCE.
  bool image_resource = false;
  // An image of the file the kernel created the process from: the process's main image.
  bool main_image = false;
  // An image named by that file's path before or after the region walk, when the two differ: the
  // process renamed its file, and no row is the main image.
  bool main_image_unidentified = false;
  LoaderMembership lists = LoaderMembership::kNone;
  LoaderReason loader_reason = LoaderReason::kNone;
  std::wstring loader_detail{};  // The error, for LoaderReason::kFailed.
  std::optional<std::uint32_t> load_count{};
  std::optional<native::LoadReason> load_reason{};
  std::optional<std::uint64_t> load_time{};  // FILETIME units.
  Relocation relocation = Relocation::kUnknown;
  std::uint64_t preferred_base = 0;  // The file's ImageBase; 0 when not read.
  ModuleArchitecture architecture = ModuleArchitecture::kUnknown;

  friend bool operator==(const ModuleRow&, const ModuleRow&) = default;
};

// How far System's user-mode views were read.
enum class SystemViewsRead : std::uint8_t {
  kRead,        // Every named view is listed.
  kIncomplete,  // The rundown was not Complete (etw::RundownCounts): a view or its name can be
                // missing.
  kNoneNamed,   // A complete one that named none of them, or had none.
  kFailed,      // None is listed.
};

// A process of a module snapshot, with the reason its region walk failed or was cut short, if it
// was.
struct ModuleProcess {
  ProcessKey key{};
  std::wstring name{};  // The image name.
  bool protected_process = false;
  // Empty when its regions were read whole; with rows, why some are missing.
  std::wstring failure{};
  // System only: the driver list failed because every driver address is withheld (a token
  // without administrator rights).
  bool drivers_withheld = false;
  // System only.
  SystemViewsRead views = SystemViewsRead::kRead;
  std::wstring views_failure{};  // The error of kFailed.
  // System only: its user-mode views left out because the rundown gave them no name.
  std::size_t unnamed_views = 0;

  friend bool operator==(const ModuleProcess&, const ModuleProcess&) = default;
};

// The processes a module snapshot reads: every process, or those of a PID or a name prefix.
struct ModuleScope {
  std::optional<std::uint32_t> pid{};
  std::wstring process{};  // A prefix of the image name, compared without case; empty: any.
  // Also reads the headers of images on a share or a mapped drive, whose server can hold the call
  // without end; otherwise their relocation and architecture stay unknown.
  bool share_headers = false;
  // System's views from a rundown that ended less than this long ago are used again (at most
  // etw::kMaxRundownReuse); 0 runs a rundown for this snapshot. A periodic refresh passes its
  // interval.
  std::chrono::milliseconds views_reuse{0};

  friend bool operator==(const ModuleScope&, const ModuleScope&) = default;
};

struct ModuleSnapshot {
  std::vector<ModuleProcess> processes;  // By PID.
  std::vector<ModuleRow> rows;           // By PID, then base.
  std::chrono::system_clock::time_point taken;
};

}  // namespace qi::snapshot
