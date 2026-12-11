#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "qi/common/expected.h"

namespace qi::native::layouts {

// The values documented calls report for a process, to compare with a layout row's reading.
struct DocumentedProcess {
  std::wstring image_path;
  std::wstring command_line;
  std::wstring current_directory;
  // The value of SystemRoot, which every Windows process environment holds.
  std::wstring system_root;
};

// This process's values: GetModuleFileNameW, GetCommandLineW, GetCurrentDirectoryW and
// GetEnvironmentVariableW(SystemRoot).
[[nodiscard]] Result<DocumentedProcess> ThisProcess();

// Reads the first loader entries of `process` through `offsets` and compares them with
// documented values: the executable first, at the PEB image base, named `image_path`; each entry
// a module of K32EnumProcessModulesEx with the K32GetModuleFileNameExW path and the
// K32GetModuleInformation size; the load time between process creation (GetProcessTimes) and
// now. Flags, load reason and the DDAG node have no documented value: Flags must pass
// PlausibleLoaderFlags, the load reason be one the loader defines, and the DDAG node list the
// entry in its Modules list with a nonzero load count. Fails with ERROR_INVALID_DATA naming the
// first difference, or with the error of a read. `process` needs PROCESS_QUERY_INFORMATION and
// PROCESS_VM_READ.
[[nodiscard]] Result<void> CheckPebLoaderRow(HANDLE process, const PebLoaderOffsets& offsets,
                                             ProcessWidth width, std::wstring_view image_path);

// Reads the parameters of `process` through `offsets` and compares them with `expected`: the
// block normalized, the command line exactly, image path and current directory ignoring case
// and a trailing backslash, and an environment block with a SystemRoot entry (name ignoring
// case) of expected.system_root. EnvironmentSize has no documented value: it must lie between
// the block's length and the end of its memory region (VirtualQueryEx). Fails as
// CheckPebLoaderRow does.
[[nodiscard]] Result<void> CheckProcessParametersRow(HANDLE process,
                                                     const ProcessParametersOffsets& offsets,
                                                     ProcessWidth width,
                                                     const DocumentedProcess& expected);

// Loads psapi.dll twice and compares the DDAG load count read through `offsets` (64-bit) before
// and after the second load: it must rise by one. Fails as CheckPebLoaderRow does; a pinned
// psapi.dll (load count 0xFFFFFFFF) fails too.
[[nodiscard]] Result<void> CheckLoadCountInThisProcess(const PebLoaderOffsets& offsets);

// Whether a LDR_DATA_TABLE_ENTRY.Flags value has the bits every listed entry carries
// (InLegacyLists, InIndexes, InExceptionTable) and none of MarkedForRemoval, LoadInProgress and
// ProcessAttachFailed.
[[nodiscard]] bool PlausibleLoaderFlags(std::uint32_t flags) noexcept;

}  // namespace qi::native::layouts
