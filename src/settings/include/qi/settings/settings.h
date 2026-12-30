#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/settings/settings_file.h"

namespace qi::settings {

// Keys this version reads.
inline constexpr std::wstring_view kLogFileKey = L"log.file";
inline constexpr std::wstring_view kThemeKey = L"view.theme";
// Options > Symbols: the server's URL and the cache folder; no key is no server and the default
// folder (services reads and writes their values, symbol_service.h).
inline constexpr std::wstring_view kSymbolServerKey = L"symbols.server";
inline constexpr std::wstring_view kSymbolCacheKey = L"symbols.cache";
// The keys Save Diagnostics withholds: their values name the user's servers.
inline constexpr std::array<std::wstring_view, 1> kWithheldFromDiagnostics{kSymbolServerKey};
// Options > Verify Signatures and Check Revocation Online.
inline constexpr std::wstring_view kSignaturesVerifyKey = L"signatures.verify";
inline constexpr std::wstring_view kSignaturesOnlineKey = L"signatures.online";
// The Processes tab's; services reads and writes their values (processes_view_setting.h).
inline constexpr std::wstring_view kProcessesOrderKey = L"processes.order";
inline constexpr std::wstring_view kProcessesPseudoRowsKey = L"processes.pseudo_rows";
inline constexpr std::wstring_view kProcessesColumnsKey = L"processes.columns";
inline constexpr std::wstring_view kProcessesColumnSetsKey = L"processes.column_sets";  // A list.
// The switch of a category is <key>.<name>, its colors <key>.<name>.<theme>.
inline constexpr std::wstring_view kProcessesHighlightKey = L"processes.highlight";
// In the order of snapshot::kHighlightCategories.
inline constexpr std::array<std::wstring_view, 10> kHighlightNames{
    L"exiting",  L"new", L"suspended", L"protected", L"packed",
    L"packaged", L"job", L"service",   L"dotnet",    L"own"};
inline constexpr std::wstring_view kLightColor = L"light";
inline constexpr std::wstring_view kDarkColor = L"dark";
inline constexpr std::wstring_view kProcessesHeatmapKey = L"processes.heatmap";
inline constexpr std::wstring_view kProcessesIntervalKey = L"processes.interval_ms";
inline constexpr std::wstring_view kProcessesLowerPaneKey = L"processes.lower_pane";
inline constexpr std::wstring_view kProcessesLowerViewKey = L"processes.lower_view";
// The Network tab's: Options > Resolve Addresses, its columns and its sort; services reads and
// writes their values (network_view_setting.h).
inline constexpr std::wstring_view kNetworkResolveKey = L"network.resolve";
inline constexpr std::wstring_view kNetworkColumnsKey = L"network.columns";
inline constexpr std::wstring_view kNetworkOrderKey = L"network.order";

// The column sets a file can hold: <kProcessesColumnSetsKey>.0 to .19.
inline constexpr std::size_t kMostColumnSetKeys = 20;
// The longest values this version writes, in characters. The symbols. keys: the longest path of
// Windows, and the most text an edit control lets the user enter. The others: a column list.
inline constexpr std::size_t kLongestSymbolValue = 32'767;
inline constexpr std::size_t kLongestViewValue = 4096;

// The longest value this version writes for `key`; nullopt for a key it does not read. A new key
// goes in its list: a save that needs room leaves out the keys that are not read first.
[[nodiscard]] std::optional<std::size_t> LongestValueOf(std::wstring_view key);

// View > Theme: Light, Dark, or System, which follows Windows' app mode.
enum class ThemeSetting : std::uint8_t { kLight, kDark, kSystem };

// An immutable settings value: defaults, or the keys of qinternals.conf. Keys this version does
// not read are kept, so a save preserves them. Copies share one map. A list is stored as indexed
// keys, <prefix>.0, <prefix>.1 and so on.
class Settings {
 public:
  Settings();
  explicit Settings(SettingsValues values);

  // log.file: attach the debug log file at start (Help > Debug Log File). Default false; a
  // value other than true or false reads as the default.
  [[nodiscard]] bool log_file() const;
  [[nodiscard]] Settings WithLogFile(bool attach) const;
  // view.theme: light, dark or system. Default system; another value reads as the default.
  [[nodiscard]] ThemeSetting theme() const;
  [[nodiscard]] Settings WithTheme(ThemeSetting theme) const;

  [[nodiscard]] std::optional<std::wstring> Value(std::wstring_view key) const;
  // Throws std::invalid_argument for a key or value qinternals.conf cannot hold (IsValidKey,
  // a line break, or the key version).
  [[nodiscard]] Settings WithValue(std::wstring_view key, std::wstring_view value) const;
  // Without `key`, which then reads as its default.
  [[nodiscard]] Settings WithoutValue(std::wstring_view key) const;
  // <prefix>.0, <prefix>.1 and so on, up to the first missing index.
  [[nodiscard]] std::vector<std::wstring> List(std::wstring_view prefix) const;
  // Replaces every <prefix>.<n> key with `values`. Throws as WithValue.
  [[nodiscard]] Settings WithList(std::wstring_view prefix,
                                  std::span<const std::wstring> values) const;

  [[nodiscard]] const SettingsValues& values() const noexcept { return *values_; }

  friend bool operator==(const Settings& a, const Settings& b) { return *a.values_ == *b.values_; }

 private:
  std::shared_ptr<const SettingsValues> values_;
};

}  // namespace qi::settings
