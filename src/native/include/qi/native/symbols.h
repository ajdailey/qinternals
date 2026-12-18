#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/kits_feedback.h"

namespace qi::native {

// The symbol DLLs shipped beside the programs.
inline constexpr std::wstring_view kDbgHelpFile = L"dbghelp.dll";
inline constexpr std::wstring_view kMsDiaFile = L"msdia140.dll";  // Reads PDBs for dbghelp.dll.

// The first RT_VERSION resource of each loaded symbol DLL, empty where it has none.
struct SymbolDllVersions {
  std::vector<std::byte> dbghelp{};
  std::vector<std::byte> msdia{};
};

// Where a name came from.
enum class SymbolSource : std::uint8_t {
  kPdb,
  kExports,  // The image's export table: the nearest export below the address, or its neighbor.
  kOther,
};

struct FoundSymbol {
  std::wstring name{};       // Undecorated.
  std::uint64_t offset = 0;  // From the symbol's start to the address.
  SymbolSource source = SymbolSource::kOther;
  std::wstring pdb{};  // The PDB read; empty when there is none.
};

// The symbol engine's state (enrich::SymbolEngine), for About, qi --version and Save Diagnostics.
struct SymbolEngineInfo {
  std::wstring folder{};           // Holds the two DLLs, as the loader reports them.
  std::wstring dbghelp_version{};  // File versions, "a.b.c.d"; empty when one cannot be read.
  std::wstring msdia_version{};
  std::optional<Error> unavailable{};  // Why there are no symbols; the fields above are then empty.
};

// An address in an image file: its full path and the address relative to the image's base.
struct ImageAddress {
  std::wstring image;
  std::uint32_t rva = 0;
};

// Where the export `name` of the module `module` loaded in this process lies, for a lookup that
// needs a known address (the symbol server's test names ntdll.dll's NtClose). Fails with the
// error of GetModuleHandleW or GetProcAddress.
[[nodiscard]] Result<ImageAddress> ExportAddress(std::wstring_view module, const char* name);

// The two symbol DLLs of one folder with a DbgHelp session, the only DbgHelp access in
// QInternals. DbgHelp is single-threaded: the owner makes one call at a time, across every session
// in the process. Open, Find and the destructor block on file reads: never on the UI thread while
// it serves windows.
class SymbolSession {
 public:
  // Loads the DLLs from `folder`, resolves the functions and initializes a session. Each file is
  // hashed, compared with the hash pinned at build time and kept unchangeable until it is loaded;
  // then it loads by full path, and the path read back must be the one asked for. Fails when a DLL
  // is missing, differs, does not load or lacks a function. msdia140.dll loads first, so that
  // dbghelp.dll's later load of that name returns this copy. symsrv.dll is never loaded: no search
  // path names a symbol server. Changes nothing process-wide: ApplyLoaderRules does.
  //
  // With `feedback` kOn (QueryKitsFeedback), dbghelp.dll is kept from reading the setting: while
  // the session is initialized, about a millisecond, HKEY_LOCAL_MACHINE is redirected in the whole
  // process. No other thread may open an HKLM key then, so the caller opens the session before it
  // starts a thread. Fails when the redirect cannot be set, never initializing without it.
  [[nodiscard]] static Result<SymbolSession> Open(const std::wstring& folder,
                                                  KitsFeedback feedback);

  SymbolSession(SymbolSession&& other) noexcept;
  SymbolSession& operator=(SymbolSession&& other) noexcept;
  SymbolSession(const SymbolSession&) = delete;
  SymbolSession& operator=(const SymbolSession&) = delete;
  // Ends the session and unloads the DLLs, except that msdia140.dll stays loaded after a Find:
  // dbghelp.dll keeps a reference to it.
  ~SymbolSession();

  // The folder the DLLs are in: the final path of the one given, its links followed.
  [[nodiscard]] const std::wstring& folder() const noexcept;
  [[nodiscard]] const SymbolDllVersions& versions() const noexcept;
  // Whether Open kept the feedback setting from dbghelp.dll.
  [[nodiscard]] bool feedback_hidden() const noexcept;

  // The symbol at `rva` in the image file at `image` (a full path). Searches the image's folder for
  // the PDB, then `pdb_folder` when given (a symbol cache's folder for this PDB); never the path
  // the image records for it, a symbol server or _NT_SYMBOL_PATH. The image is loaded into the
  // session for this call only. Refuses an image on a network drive or share, and an image folder
  // or `pdb_folder` whose name holds ';', which separates search paths. The error of an address
  // without a name says which symbols DbgHelp loaded.
  [[nodiscard]] Result<FoundSymbol> Find(const std::wstring& image, std::uint32_t rva,
                                         std::wstring_view pdb_folder = {});

 private:
  struct State;
  explicit SymbolSession(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
