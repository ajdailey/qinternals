#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::settings {
class Settings;
class SettingsLocation;
}  // namespace qi::settings

namespace qi::services {

// Microsoft's public symbol server, which Options > Symbols fills in on request.
inline constexpr std::wstring_view kMicrosoftSymbolServer =
    L"https://msdl.microsoft.com/download/symbols";

// Options > Symbols: the server (empty: none, and no symbol request leaves the computer) and the
// cache folder.
struct SymbolChoice {
  std::wstring server;
  std::wstring cache;

  friend bool operator==(const SymbolChoice&, const SymbolChoice&) = default;
};

// Why Options > Symbols refuses a choice.
enum class SymbolChoiceProblem : std::uint8_t {
  kNotHttps,        // The server's URL is not https://.
  kNoHost,          // Nothing after https://.
  kCredentials,     // user:pass@ in the URL.
  kQuery,           // A '?' in the URL.
  kFragment,        // A '#' in the URL.
  kUrlCharacter,    // A space, a control character or a backslash in the URL.
  kCacheNotLocal,   // The cache folder is not a full path on a drive letter.
  kCacheCharacter,  // A ';' or a control character in the cache folder.
};

// Nullopt for a choice Options > Symbols accepts.
[[nodiscard]] std::optional<SymbolChoiceProblem> CheckSymbolChoice(const SymbolChoice& choice);

// The cache folder when none is chosen: Symbols in the settings folder (%LOCALAPPDATA%\QInternals
// installed, the executable's folder portable); empty without a settings folder.
[[nodiscard]] std::wstring DefaultSymbolCache(const settings::SettingsLocation* location);

// The choice `settings` holds (symbols.server, symbols.cache), the cache defaulted.
[[nodiscard]] SymbolChoice SymbolChoiceOf(const settings::Settings& settings,
                                          const settings::SettingsLocation* location);

// What Test found: the name of NtClose in this system's ntdll.dll from its PDB.
struct SymbolTestResult {
  std::wstring symbol;  // NtClose, or the name the PDB gives that address.
  std::wstring pdb;     // The PDB's file name.
  std::uint64_t size = 0;
  bool downloaded = false;  // False: it was in the cache.
  std::chrono::milliseconds took{0};

  friend bool operator==(const SymbolTestResult&, const SymbolTestResult&) = default;
};

// Test's and OpenCache's error code (ERROR_CANNOT_MAKE) for a missing cache folder that a run as
// administrator does not create, since the folder above it is not confirmed to be the user's.
inline constexpr std::uint32_t kErrorCacheNotCreated = 82;

struct SymbolCacheCleared {
  std::size_t removed = 0;
  std::size_t kept = 0;  // In use, so not deleted.

  friend bool operator==(const SymbolCacheCleared&, const SymbolCacheCleared&) = default;
};

// Options > Symbols. Called on the controller thread; every result arrives there through the
// Dispatcher. Busy methods require a guard raising the busy count, as LogService's do.
class SymbolService {
 public:
  SymbolService() = default;
  SymbolService(const SymbolService&) = delete;
  SymbolService& operator=(const SymbolService&) = delete;
  SymbolService(SymbolService&&) = delete;
  SymbolService& operator=(SymbolService&&) = delete;
  virtual ~SymbolService() = default;

  // The choice in force.
  [[nodiscard]] virtual SymbolChoice choice() const = 0;
  [[nodiscard]] virtual std::wstring default_cache() const = 0;
  // Puts `choice`, which CheckSymbolChoice accepts, in force for the symbol engine and saves it as
  // SettingsService::SaveTheme saves; a cache equal to the default is saved as no key.
  virtual void Apply(const SymbolChoice& choice) = 0;
  // Busy, I/O pool: the PDB of this system's ntdll.dll, from the cache of `choice` or downloaded
  // from its server, and the name of NtClose in it. Cancel stops a download at once.
  [[nodiscard]] virtual Ticket Test(SymbolChoice choice, std::uint64_t generation, BusyGuard busy,
                                    Completion<SymbolTestResult> done) = 0;
  // Busy, I/O pool: the cache layout's files in `cache` deleted (enrich::ClearSymbolCache).
  [[nodiscard]] virtual Ticket ClearCache(std::wstring cache, std::uint64_t generation,
                                          BusyGuard busy, Completion<SymbolCacheCleared> done) = 0;
  // Busy, I/O pool: `cache` created owner-only when missing, then opened in the shell.
  [[nodiscard]] virtual Ticket OpenCache(std::wstring cache, std::uint64_t generation,
                                         BusyGuard busy, Completion<void> done) = 0;
};

}  // namespace qi::services
