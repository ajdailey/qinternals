#include "qi/startup/about.h"

#include <array>
#include <format>
#include <utility>

#include "qi/common/version.h"
#include "qi/native/elevation.h"
#include "qi/native/string_table.h"
#include "qi/startup/about_resource_ids.h"

namespace qi::startup {
namespace {

constexpr std::uint32_t kFirstWindows11Build = 22000;
constexpr std::wstring_view kWindowsPrefix = L"Windows ";
constexpr std::wstring_view kTen = L"10 ";

[[nodiscard]] native::Machine BuildMachine() noexcept {
  return kArchitecture == L"arm64" ? native::Machine::kArm64 : native::Machine::kX64;
}

[[nodiscard]] std::wstring_view MachineName(native::Machine machine) noexcept {
  switch (machine) {
    case native::Machine::kX64:
      return L"x64";
    case native::Machine::kArm64:
      return L"ARM64";
    case native::Machine::kX86:
      return L"x86";
    case native::Machine::kOther:
      return L"?";
  }
  return L"?";
}

[[nodiscard]] std::wstring SymbolsLine(const std::optional<native::SymbolEngineInfo>& symbols,
                                       const AboutStrings& strings) {
  if (!symbols) {
    return std::vformat(strings.no_symbols, std::make_wformat_args(strings.unknown));
  }
  if (symbols->unavailable) {
    const std::wstring reason = symbols->unavailable->ToString();
    return std::vformat(strings.no_symbols, std::make_wformat_args(reason));
  }
  const std::wstring& dbghelp =
      symbols->dbghelp_version.empty() ? strings.unknown : symbols->dbghelp_version;
  const std::wstring& symsrv =
      symbols->symsrv_version.empty() ? strings.unknown : symbols->symsrv_version;
  const std::wstring& msdia =
      symbols->msdia_version.empty() ? strings.unknown : symbols->msdia_version;
  return std::vformat(strings.symbols,
                      std::make_wformat_args(dbghelp, symsrv, msdia, symbols->folder));
}

}  // namespace

std::wstring EditionName(std::wstring_view product_name, std::optional<std::uint32_t> build,
                         std::wstring_view installation_type) {
  if (product_name.starts_with(kWindowsPrefix)) {
    product_name.remove_prefix(kWindowsPrefix.size());
  }
  std::wstring edition(product_name);
  if (installation_type == L"Client" && build && *build >= kFirstWindows11Build &&
      edition.starts_with(kTen)) {
    edition.replace(0, 2, L"11");
  }
  return edition;
}

AboutInfo QueryAboutInfo(const settings::SettingsLocation* location,
                         const native::SymbolEngineInfo* symbols) {
  AboutInfo info{.version = std::wstring(kVersion), .process_machine = BuildMachine()};
  if (const Result<native::WindowsBuild> build = native::QueryWindowsBuild()) {
    info.build = *build;
  }
  if (const Result<native::WindowsEdition> edition = native::QueryWindowsEdition()) {
    info.edition = EditionName(edition->product_name,
                               info.build ? std::optional(info.build->build) : std::nullopt,
                               edition->installation_type);
    info.display_version = edition->display_version;
    info.ubr = edition->ubr;
  }
  if (const Result<native::Machine> machine = native::QueryOsMachine()) {
    info.os_machine = *machine;
  }
  if (const Result<native::Elevation> elevation = native::QueryElevation()) {
    info.elevated = elevation->elevated;
  }
  if (const Result<native::PrivilegeState> state =
          native::QueryPrivilegeState(native::Privilege::kDebug)) {
    info.debug_privilege = *state;
  }
  if (location != nullptr) {
    info.settings_folder = location->folder();
    info.portable = location->portable();
  }
  if (symbols != nullptr) {
    info.symbols = *symbols;
  }
  return info;
}

Result<AboutStrings> LoadAboutStrings() {
  AboutStrings strings;
  const std::array<std::pair<std::uint16_t, std::wstring*>, 16> table = {{
      {IDS_ABOUT_TITLE, &strings.title},
      {IDS_ABOUT_VERSION, &strings.version},
      {IDS_ABOUT_WINDOWS, &strings.windows},
      {IDS_ABOUT_PROCESS, &strings.process},
      {IDS_ABOUT_EMULATED, &strings.emulated},
      {IDS_ABOUT_ELEVATED, &strings.elevated},
      {IDS_ABOUT_NOT_ELEVATED, &strings.not_elevated},
      {IDS_ABOUT_DEBUG_ENABLED, &strings.debug_enabled},
      {IDS_ABOUT_DEBUG_DISABLED, &strings.debug_disabled},
      {IDS_ABOUT_DEBUG_NOT_HELD, &strings.debug_not_held},
      {IDS_ABOUT_SETTINGS, &strings.settings},
      {IDS_ABOUT_ON, &strings.on},
      {IDS_ABOUT_OFF, &strings.off},
      {IDS_ABOUT_UNKNOWN, &strings.unknown},
      {IDS_ABOUT_SYMBOLS, &strings.symbols},
      {IDS_ABOUT_NO_SYMBOLS, &strings.no_symbols},
  }};
  for (const auto& [id, field] : table) {
    Result<std::wstring> text = native::LoadResourceString(id);
    if (!text) {
      return std::unexpected(text.error());
    }
    *field = *std::move(text);
  }
  return strings;
}

std::vector<std::wstring> FormatAbout(const AboutInfo& info, const AboutStrings& strings) {
  const std::wstring& unknown = strings.unknown;
  const std::wstring build = info.build
                                 ? (info.ubr ? std::format(L"{}.{}", info.build->build, *info.ubr)
                                             : std::format(L"{}", info.build->build))
                                 : unknown;
  const std::wstring os = info.os_machine ? std::wstring(MachineName(*info.os_machine)) : unknown;
  std::wstring machine(MachineName(info.process_machine));
  if (info.os_machine && *info.os_machine != info.process_machine) {
    machine = std::vformat(strings.emulated, std::make_wformat_args(machine, os));
  }
  const std::wstring& elevation =
      info.elevated ? (*info.elevated ? strings.elevated : strings.not_elevated) : unknown;
  const std::wstring* debug = &unknown;
  if (info.debug_privilege) {
    switch (*info.debug_privilege) {
      case native::PrivilegeState::kEnabled:
        debug = &strings.debug_enabled;
        break;
      case native::PrivilegeState::kDisabled:
        debug = &strings.debug_disabled;
        break;
      case native::PrivilegeState::kNotHeld:
        debug = &strings.debug_not_held;
        break;
    }
  }
  std::wstring windows_name = info.edition.empty() ? unknown : info.edition;
  if (!info.display_version.empty()) {
    windows_name.append(L" ").append(info.display_version);
  }
  const std::wstring& folder = info.settings_folder.empty() ? unknown : info.settings_folder;
  const std::wstring& portable = info.portable ? strings.on : strings.off;
  return {
      std::vformat(strings.title, std::make_wformat_args(info.version)),
      std::vformat(strings.version, std::make_wformat_args(info.version)),
      std::vformat(strings.windows, std::make_wformat_args(windows_name, build, os)),
      std::vformat(strings.process, std::make_wformat_args(machine, elevation, *debug)),
      std::vformat(strings.settings, std::make_wformat_args(folder, portable)),
      SymbolsLine(info.symbols, strings),
  };
}

}  // namespace qi::startup
