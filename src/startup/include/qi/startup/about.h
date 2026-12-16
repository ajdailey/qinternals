#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/scoped_privilege.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/native/windows_build.h"
#include "qi/settings/location.h"

namespace qi::startup {

// The runtime facts About and qi --version show. Each query that failed leaves its field empty.
struct AboutInfo {
  std::wstring version{};
  std::wstring edition{};  // "11 Pro" (EditionName).
  std::wstring display_version{};
  std::optional<native::WindowsBuild> build{};
  std::optional<std::uint32_t> ubr{};
  std::optional<native::Machine> os_machine{};
  native::Machine process_machine = native::Machine::kOther;  // The machine this build targets.
  std::optional<bool> elevated{};
  std::optional<native::PrivilegeState> debug_privilege{};
  std::wstring settings_folder{};
  bool portable = false;
  std::optional<native::SymbolEngineInfo> symbols{};
};

// The edition from ProductName without its "Windows " prefix. On a client build 22000 or later,
// whose ProductName still reads "Windows 10", the 10 becomes 11.
[[nodiscard]] std::wstring EditionName(std::wstring_view product_name,
                                       std::optional<std::uint32_t> build,
                                       std::wstring_view installation_type);

// Reads the facts: the Windows build and edition, the OS machine, elevation, SeDebugPrivilege
// in the process token. Blocks on registry and token queries: call it from a worker. `location`
// is null when no settings folder was chosen, `symbols` when no symbol engine was made.
[[nodiscard]] AboutInfo QueryAboutInfo(const settings::SettingsLocation* location,
                                       const native::SymbolEngineInfo* symbols);

// The patterns and words the About lines use, from the program's string table
// (about_resource_ids.h); {} is a std::format field.
struct AboutStrings {
  std::wstring title{};     // "QInternals {}": version.
  std::wstring version{};   // "Version: {}"
  std::wstring windows{};   // "Windows: {}, build {}, {}": edition and display version, build, OS.
  std::wstring process{};   // "Process: {}, {}, {}": machine, elevation, SeDebugPrivilege.
  std::wstring emulated{};  // "{} on {}": process machine, OS machine.
  std::wstring elevated{};
  std::wstring not_elevated{};
  std::wstring debug_enabled{};
  std::wstring debug_disabled{};
  std::wstring debug_not_held{};
  std::wstring settings{};  // "Settings: {} (portable {})": folder, on or off.
  std::wstring on{};
  std::wstring off{};
  std::wstring unknown{};
  std::wstring symbols{};     // "Symbols: ... {}, ... {}, ... {} in {}": versions, folder.
  std::wstring no_symbols{};  // "Symbols: unavailable: {}": the reason.
};

// The strings from the running executable's string table.
[[nodiscard]] Result<AboutStrings> LoadAboutStrings();

// The title line, then one line per fact: version, Windows, process, settings, symbols. Throws
// std::format_error for a pattern with a bad field.
[[nodiscard]] std::vector<std::wstring> FormatAbout(const AboutInfo& info,
                                                    const AboutStrings& strings);

}  // namespace qi::startup
