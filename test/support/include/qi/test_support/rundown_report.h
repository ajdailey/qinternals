#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/native/windows_build.h"

namespace qi::test_support {

// Everything a rundown reports, for a failure message: the Windows build, the counts, every FileIo
// opcode and other event class received, the name payload sizes, and each view of `pid` with its
// file key and whether a name event had that key. The executable links qi::etw.
[[nodiscard]] inline std::wstring RundownReport(const etw::RundownViews& rundown,
                                                std::uint32_t pid) {
  const Result<native::WindowsBuild> build = native::QueryWindowsBuild();
  const etw::RundownCounts& counts = rundown.counts;
  std::wstring text = std::format(L"Windows build {}\n{}\nFileIo events by opcode:",
                                  build ? build->build : 0U, etw::ToText(counts));
  for (std::size_t opcode = 0; opcode < counts.file_io.size(); ++opcode) {
    if (counts.file_io.at(opcode) != 0) {
      text += std::format(L" {}:{}", opcode, counts.file_io.at(opcode));
    }
  }
  text += L"\nother events:";
  for (const etw::ProviderEvents& other : counts.others) {
    text += std::format(L" {:08X}-{:04X}-{:04X}:{}", other.provider.data1, other.provider.data2,
                        other.provider.data3, other.events);
  }
  text += L"\nname payload bytes:";
  const std::array<std::pair<unsigned, etw::PayloadSizes>, 3> sizes{
      {{etw::file_io::kName, counts.name_sizes},
       {etw::file_io::kFileCreate, counts.file_create_sizes},
       {etw::file_io::kFileRundown, counts.file_rundown_sizes}}};
  for (const auto& [opcode, size] : sizes) {
    text += std::format(L" opcode {}: {} to {};", opcode, size.smallest, size.largest);
  }
  std::size_t named = 0;
  std::wstring listed;
  for (const etw::MappedView& view : rundown.views) {
    named += view.nt_path.empty() ? 0 : 1;
    if (view.pid == pid) {
      listed +=
          std::format(L"\n  {:#x} size {:#x} key {:#x} name event {} {}", view.base, view.size,
                      view.file_key, view.name_event ? L"yes" : L"no", view.nt_path);
    }
  }
  text += std::format(L"\nviews {}, named {}; those of PID {}:", rundown.views.size(), named, pid);
  return text + listed;
}

}  // namespace qi::test_support
