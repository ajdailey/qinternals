#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "qi/common/process_key.h"
#include "qi/services/module_service.h"

namespace qi::services {

// The file of a row, for a check of its signature, version or headers.
struct CheckedFile {
  std::wstring nt_path{};  // Decides when there is one: Windows names it.
  // The Win32 path, without an NT path: with `process`, that process's image path as a snapshot
  // read it; without, a loader path, which the process writes.
  std::wstring path{};
  // The process whose image the file is, or with `base` the process that maps it there: the check
  // reads its path again (enrich::FileTarget).
  std::optional<ProcessKey> process{};
  std::optional<std::uint64_t> base{};
  bool data = false;  // With `base`: a mapped data file, not an image (enrich::FileTarget::data).
  bool main_image = false;  // With `base`: the process's main image (enrich::FileTarget).

  [[nodiscard]] bool empty() const noexcept { return nt_path.empty() && path.empty(); }

  friend auto operator<=>(const CheckedFile&, const CheckedFile&) = default;
};

// The mapped file of a module row; empty for one without a file. The loader path stands only in a
// row without an NT path, never for one whose NT path cannot be opened. A process's own mapping
// carries its process and base, so a check reads the name mapped there again.
[[nodiscard]] inline CheckedFile FileOf(const FoundModule& module) {
  if (!module.failure.empty()) {
    return {};
  }
  if (module.row.nt_path.empty()) {
    return {.path = module.row.loader_path};
  }
  // Idle and System map no file of their own: a driver's path is the system's.
  constexpr std::uint32_t kSystemPid = 4;
  const ProcessKey& process = module.row.process;
  if (process.pid == 0 || process.pid == kSystemPid) {
    return {.nt_path = module.row.nt_path};
  }
  return {.nt_path = module.row.nt_path,
          .process = process,
          .base = module.row.base,
          .data = module.row.kind == snapshot::ModuleKind::kMapped,
          .main_image = module.row.main_image};
}

// The name of the mapped file, or else of the path the row shows.
[[nodiscard]] inline std::wstring FileNameOf(const FoundModule& module) {
  const std::wstring& path = !module.mapped_file.empty() ? module.mapped_file
                             : !module.path.empty()      ? module.path
                                                         : module.row.nt_path;
  return path.substr(path.rfind(L'\\') + 1);
}

}  // namespace qi::services
