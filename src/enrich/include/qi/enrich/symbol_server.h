#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "qi/pe/debug_info.h"

namespace qi::enrich {

// Microsoft's public symbol server, which Options > Symbols fills in on request.
inline constexpr std::wstring_view kMicrosoftSymbolServer =
    L"https://msdl.microsoft.com/download/symbols";

// Where symbols come from: a server (empty: none, so no request leaves the computer) and the cache
// folder downloads go to.
struct SymbolServerConfig {
  std::wstring server;
  std::wstring cache;
  // The cache folder was chosen in Options > Symbols, not the default: the folders above it are
  // checked too, and a run as administrator gives what it makes in a folder that is not the user's
  // the security of that folder (native::PrivateFolder::Ancestors::kChecked).
  bool chosen = false;

  friend bool operator==(const SymbolServerConfig&, const SymbolServerConfig&) = default;
};

// Why a server URL is refused.
enum class ServerUrlProblem : std::uint8_t {
  kNotHttps,     // Another scheme, http:// included.
  kNoHost,       // Nothing after https://.
  kCredentials,  // user:pass@ before the host.
  kQuery,        // A '?'.
  kFragment,     // A '#'.
  kCharacter,    // A space, a control character or a backslash.
};

// Nullopt for a URL Options > Symbols accepts: empty (no server), or https:// with a host, no user
// information, query or fragment, and no space, control character or backslash. The scheme is
// matched without case.
[[nodiscard]] std::optional<ServerUrlProblem> CheckServerUrl(std::wstring_view url);

// Why a cache folder is refused.
enum class CacheFolderProblem : std::uint8_t {
  kNotLocalPath,  // Not a full path on a drive letter (C:\...).
  kCharacter,     // A ';', which separates symbol search paths, or a control character.
};

// Nullopt for a full drive path without ';' or a control character.
[[nodiscard]] std::optional<CacheFolderProblem> CheckCacheFolder(std::wstring_view folder);

// A PDB the cache and the server know it by: the file name, checked, and the key
// <GUID><age> (32 upper-case hex digits of the GUID as text, then the age in hex).
struct PdbKey {
  std::wstring name;
  std::wstring key;
  pe::PdbReference reference;

  friend bool operator==(const PdbKey&, const PdbKey&) = default;
};

// The key text of `reference`.
[[nodiscard]] std::wstring KeyText(const pe::PdbReference& reference);

// Whether `name` can be a file and a URL path segment: 1 to 255 characters, none of them a control
// character or one of \ / : * ? " < > | ; # %, not "." or "..", not ending in a dot or space, and
// not a reserved device name (CON, PRN, AUX, NUL, CONIN$, CONOUT$, COM0 to COM9, LPT0 to LPT9 and
// their superscript-digit forms), with or without an extension, case ignored: Windows opens the
// device for such a final path component.
[[nodiscard]] bool IsPlainFileName(std::wstring_view name) noexcept;

// The host (and port) of an https:// URL CheckServerUrl accepts: what the dialog names in a
// failure, and no log line does.
[[nodiscard]] std::wstring HostOf(std::wstring_view server);

// <server>/<name>/<key>/<name>, with a trailing '/' of the server dropped.
[[nodiscard]] std::wstring PdbUrl(std::wstring_view server, const PdbKey& pdb);

}  // namespace qi::enrich
