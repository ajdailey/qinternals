#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/modules.h"
#include "qi/paths/file_identity.h"
#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshot.h"

namespace qi::snapshot::detail {

// The loader reason of an image the loader lists lack: kNotListed when every list was read whole,
// kIncomplete when one stopped early, else the reason of the first list that failed, with its
// error as the detail. ERROR_ACCESS_DENIED is kProtected or kAccessDenied by `protected_process`,
// and kFailed when the protection level is unknown (nullopt).
struct AbsentReason {
  LoaderReason reason = LoaderReason::kNotListed;
  std::wstring detail;
};
[[nodiscard]] AbsentReason ReasonForAbsent(const native::LoaderLists& lists,
                                           std::optional<bool> protected_process);

// Whether the image at a base is mapped not executable; nullopt when unknown.
using NotExecutableQuery = std::function<std::optional<bool>(std::uint64_t base)>;

// The identity of the file at an NT path; an error for a file not opened.
using IdentityQuery = std::function<Result<paths::FileIdentity>(const std::wstring& nt_path)>;

// The NT path of the file the kernel created a process from (native::QueryNtImagePath), read
// before and after its region walk.
struct ImagePathReads {
  Result<std::wstring> before;
  Result<std::wstring> after;

  // Both read, and different: the process renamed its file during the walk.
  [[nodiscard]] bool Renamed() const;
};

// One process's rows: each named mapped view and each image allocation, joined by base with the
// loader lists (an image in both lists is one kBoth row, its fields from the native entry), then
// each loader entry no allocation holds, by base. `not_executable` is asked for an image in no
// list only. An image row is the main image when its NT path is the image path both `image_path`
// reads gave; the loader list, which the process writes, does not decide it. When the two differ,
// no row is the main image, and each image row named by either is
// ModuleRow::main_image_unidentified. When a read gave a path and no row is either (a rename away
// and back, or one read failing), so is each image row whose file `identify` gives the identity of
// a file a read names, and the image row at the PEB's base (native::LoaderLists::image_base), which
// the process writes. Relocation and architecture stay unknown (ApplyImageHeaders).
[[nodiscard]] std::vector<ModuleRow> JoinModules(const ProcessKey& process,
                                                 std::span<const native::MappedRegion> regions,
                                                 const native::LoaderLists& lists,
                                                 std::optional<bool> protected_process,
                                                 const NotExecutableQuery& not_executable,
                                                 const ImagePathReads& image_path,
                                                 const IdentityQuery& identify = {});

// The System process's rows: one image per kernel driver.
[[nodiscard]] std::vector<ModuleRow> DriverRows(const ProcessKey& system,
                                                std::span<const native::KernelDriver> drivers);

// The file an image row's headers are read from: \\?\GLOBALROOT and the NT path, else the loader
// path; empty for a mapped view or a row with neither.
[[nodiscard]] std::wstring HeaderPath(const ModuleRow& row);

// Sets the preferred base, the relocation and the architecture from the file's headers; with
// `size_from_file`, the size too (a kernel driver). An image whose file was not read keeps
// Relocation::kUnknown; a kWow64 row is then kX86.
void ApplyImageHeaders(ModuleRow& row, const std::optional<pe::ImageHeaders>& headers,
                       bool size_from_file);

}  // namespace qi::snapshot::detail
