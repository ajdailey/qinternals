#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "qi/common/expected.h"
#include "remote_memory.h"

namespace qi::native::layouts {

// One loader entry decoded through a PebLoaderOffsets row.
struct LoaderEntry {
  std::uint64_t address = 0;  // Of the entry in the process
  std::uint64_t dll_base = 0;
  std::uint32_t size_of_image = 0;
  std::wstring full_name;
  std::wstring base_name;
  std::uint32_t flags = 0;
  std::uint64_t ddag_node = 0;
  std::uint32_t load_count = 0;  // LDR_DDAG_NODE.LoadCount; 0 when ddag_node is 0
  std::uint64_t load_time = 0;   // FILETIME units
  std::uint32_t load_reason = 0;
};

// How a walk of InLoadOrderModuleList ended.
enum class LoaderWalkEnd : std::uint8_t {
  kComplete,  // Back at the list head.
  kStopped,   // The caller's visit stopped it.
  kTooLong,   // LoaderLimits::links entries before the head, or names past name_bytes.
  kCycle,     // A link to an entry already decoded.
  // A link of 0, an entry or name that cannot be read, or a Blink that does not name the entry
  // before it: the list changed during the walk (no loader lock is taken).
  kChanged,
};

// What a walk decodes before it ends with kTooLong.
struct LoaderLimits {
  // Of all names. 500 modules with paths of 200 characters have 0.2 MiB.
  static constexpr std::size_t kNameBytes = std::size_t{8} << 20U;

  std::size_t links = 0;
  std::size_t name_bytes = kNameBytes;
};

struct LoaderList {
  std::vector<LoaderEntry> entries;  // In list order, up to where the walk ended.
  LoaderWalkEnd end = LoaderWalkEnd::kComplete;
};

// The PEB of `width` (QueryPebAddress); fails with ERROR_NOT_SUPPORTED for a process without one
// (a native process read as WOW64). `process` needs PROCESS_QUERY_LIMITED_INFORMATION.
[[nodiscard]] Result<std::uint64_t> PebOfWidth(HANDLE process, ProcessWidth width);

// The InLoadOrderModuleList of the process whose PEB is at `peb`, decoded entry by entry within
// `limits`. Fails only when the PEB, PEB.Ldr or the list head cannot be read; a cycle or
// a list that changes during the walk ends it with the entries decoded so far.
[[nodiscard]] Result<LoaderList> ReadLoaderList(const RemoteMemory& memory, std::uint64_t peb,
                                                const PebLoaderOffsets& offsets, ProcessWidth width,
                                                const LoaderLimits& limits);

// The first `count` entries, fewer when the list ends: a check of a layout row against a live
// process, not the loader walk. A cycle or a changed list fails with ERROR_INVALID_DATA.
[[nodiscard]] Result<std::vector<LoaderEntry>> ReadFirstLoaderEntries(
    const RemoteMemory& memory, std::uint64_t peb, const PebLoaderOffsets& offsets,
    ProcessWidth width, std::size_t count);

// The entry of the module loaded at `dll_base`, found within the first 4096 links; fails with
// ERROR_NOT_FOUND when the list has none, ERROR_INVALID_DATA when it changed during the walk.
[[nodiscard]] Result<LoaderEntry> FindLoaderEntry(const RemoteMemory& memory, std::uint64_t peb,
                                                  const PebLoaderOffsets& offsets,
                                                  ProcessWidth width, std::uint64_t dll_base);

// The executable's base address (PEB.ImageBaseAddress through `offsets`).
[[nodiscard]] Result<std::uint64_t> ReadImageBase(const RemoteMemory& memory, std::uint64_t peb,
                                                  const PebLoaderOffsets& offsets,
                                                  ProcessWidth width);

// RTL_USER_PROCESS_PARAMETERS fields decoded through a ProcessParametersOffsets row.
struct ProcessParameters {
  bool normalized = false;  // RTL_USER_PROC_PARAMS_NORMALIZED was set in Flags
  std::wstring current_directory;
  std::wstring image_path_name;
  std::wstring command_line;
  std::uint64_t environment = 0;
  std::uint64_t environment_size = 0;
};

// The process's parameters; `process` needs PROCESS_QUERY_LIMITED_INFORMATION and
// PROCESS_VM_READ.
[[nodiscard]] Result<ProcessParameters> ReadProcessParameters(
    HANDLE process, const ProcessParametersOffsets& offsets, ProcessWidth width);

// The parameters block at `address` of `process`. Until the target's loader normalizes the
// block, Flags lacks RTL_USER_PROC_PARAMS_NORMALIZED and each string's Buffer is an offset from
// the block, so the text is read at `address` plus Buffer.
[[nodiscard]] Result<ProcessParameters> ReadProcessParametersAt(
    HANDLE process, std::uint64_t address, const ProcessParametersOffsets& offsets,
    ProcessWidth width);

}  // namespace qi::native::layouts
