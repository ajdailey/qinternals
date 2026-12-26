#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/native/text.h"
#include "qi/native/windows_build.h"

namespace qi::test_support {

// `path` with the folder's name after each "\Users\" replaced: a log a test prints names no user.
[[nodiscard]] inline std::wstring WithoutUserNames(std::wstring_view path) {
  constexpr std::wstring_view kUsers = L"\\users\\";
  std::wstring text;
  while (!path.empty()) {
    if (path.size() < kUsers.size() ||
        !native::EqualsIgnoringCase(path.substr(0, kUsers.size()), kUsers)) {
      text += path.front();
      path.remove_prefix(1);
      continue;
    }
    text.append(path.substr(0, kUsers.size())).append(L"(user)");
    path.remove_prefix(kUsers.size());
    path.remove_prefix(std::min(path.find(L'\\'), path.size()));
  }
  return text;
}

// The file keys that an image and a name event name apart, a line each.
[[nodiscard]] inline std::wstring NameConflictLines(const etw::RundownCounts& counts) {
  std::wstring text;
  for (const etw::NameConflict& conflict : counts.name_conflicts) {
    text += std::format(L"\n  image {}, name event {}", WithoutUserNames(conflict.image),
                        WithoutUserNames(conflict.event));
  }
  return text;
}

// Everything a rundown reports, for a test to print: the Windows build, the counts, every FileIo
// opcode and other event class received, the name payload sizes, the first keys with two names, and
// each view of `pid` with its file key, whether a name event had that key and whether an image
// event named it. User folders have no name in it. The executable links qi::etw.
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
  text += std::format(L"\nkeys with an image and a name event that differ, {} of {}:",
                      counts.name_conflicts.size(), counts.keys_image_not_event);
  text += NameConflictLines(counts);
  std::size_t named = 0;
  std::wstring listed;
  for (const etw::MappedView& view : rundown.views) {
    named += view.nt_path.empty() ? 0 : 1;
    if (view.pid == pid) {
      listed += std::format(L"\n  {:#x} size {:#x} key {:#x} name event {} image name {} {}",
                            view.base, view.size, view.file_key, view.name_event ? L"yes" : L"no",
                            view.image_name ? L"yes" : L"no", WithoutUserNames(view.nt_path));
    }
  }
  text += std::format(L"\nviews {}, named {}; those of PID {}:", rundown.views.size(), named, pid);
  return text + listed;
}

// Prints RundownReport to stderr, also from a test that passes.
inline void PrintRundownReport(const etw::RundownViews& rundown, std::uint32_t pid) {
  std::fputws((RundownReport(rundown, pid) + L"\n").c_str(), stderr);
  std::fflush(stderr);
}

}  // namespace qi::test_support
