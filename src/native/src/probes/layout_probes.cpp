// Probes of the layout tables: a row must cover the running build. The 64-bit rows are read back
// from this process and checked (layout_check.h) on every build; a failed loader check runs once
// more. A WOW64 row is checked against
// a 32-bit child on its first use on a build missing from its verified list (wow64_check.h), not
// here: the probes start no process.

#include <windows.h>

#include <cstdint>
#include <expected>
#include <format>
#include <string>

#include "layouts/layout_check.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "probes/probe_list.h"
#include "process_info.h"

namespace qi::native::probes {
namespace {

using layouts::ProcessWidth;

[[nodiscard]] Outcome NoRow(std::uint32_t build) {
  if (build == 0) {
    return std::unexpected(std::wstring(L"Windows build unknown"));
  }
  return std::unexpected(std::format(L"no layout row for build {}", build));
}

[[nodiscard]] Result<void> CheckLoader64(const layouts::PebLoaderOffsets& offsets,
                                         const std::wstring& image) {
  if (Result<void> checked =
          layouts::CheckPebLoaderRow(GetCurrentProcess(), offsets, ProcessWidth::k64, image);
      !checked) {
    return checked;
  }
  return layouts::CheckLoadCountInThisProcess(offsets);
}

}  // namespace

Outcome ProbePebLoader64(const Context& context) {
  const auto* row = layouts::FindRow(layouts::PebLoaderRows(), context.build, ProcessWidth::k64);
  if (row == nullptr) {
    return NoRow(context.build);
  }
  const Result<std::wstring> image = ModuleFileName(nullptr);
  if (!image) {
    return std::unexpected(image.error().ToString());
  }
  // The walk takes no loader lock, so another thread's DLL load or unload can fail it; one retry.
  Result<void> checked = CheckLoader64(row->offsets, *image);
  if (!checked) {
    checked = CheckLoader64(row->offsets, *image);
  }
  if (!checked) {
    return std::unexpected(checked.error().ToString());
  }
  return {};
}

Outcome ProbePebLoaderWow64(const Context& context) {
  if (layouts::FindRow(layouts::PebLoaderRows(), context.build, ProcessWidth::kWow64) == nullptr) {
    return NoRow(context.build);
  }
  return {};
}

Outcome ProbeProcessParameters64(const Context& context) {
  const auto* row =
      layouts::FindRow(layouts::ProcessParametersRows(), context.build, ProcessWidth::k64);
  if (row == nullptr) {
    return NoRow(context.build);
  }
  const Result<layouts::DocumentedProcess> self = layouts::ThisProcess();
  if (!self) {
    return std::unexpected(self.error().ToString());
  }
  if (const Result<void> checked = layouts::CheckProcessParametersRow(
          GetCurrentProcess(), row->offsets, ProcessWidth::k64, *self);
      !checked) {
    return std::unexpected(checked.error().ToString());
  }
  return {};
}

Outcome ProbeProcessParametersWow64(const Context& context) {
  if (layouts::FindRow(layouts::ProcessParametersRows(), context.build, ProcessWidth::kWow64) ==
      nullptr) {
    return NoRow(context.build);
  }
  return {};
}

}  // namespace qi::native::probes
