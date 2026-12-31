#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/native/found_symbol.h"
#include "qi/native/kits_feedback.h"

namespace qi::native {

// The two symbol DLLs of one folder with a DbgHelp session, the only DbgHelp access in
// QInternals. Only the symbol helper opens one (symbol_helper.h): the DLLs parse files of any
// origin, so no other process loads them. DbgHelp is single-threaded: one call at a time.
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
  // the session is initialized HKEY_LOCAL_MACHINE is redirected in the whole process, so no other
  // thread may open an HKLM key then. Fails when the redirect cannot be set, never initializing
  // without it.
  [[nodiscard]] static Result<SymbolSession> Open(const std::wstring& folder,
                                                  KitsFeedback feedback);

  SymbolSession(SymbolSession&& other) noexcept;
  SymbolSession& operator=(SymbolSession&& other) noexcept;
  SymbolSession(const SymbolSession&) = delete;
  SymbolSession& operator=(const SymbolSession&) = delete;
  // Ends the session and unloads the DLLs, except that msdia140.dll stays loaded after a Find:
  // dbghelp.dll keeps a reference to it.
  ~SymbolSession();

  // The symbol at `rva` in the image open as `image`, whose full path is `path`. Searches the
  // path's folder for the PDB, then `pdb_folder` when given (a symbol cache's folder for this PDB);
  // never the path the image records for it, a symbol server or _NT_SYMBOL_PATH. The image is
  // loaded into the session for this call only. Refuses a folder whose name holds ';', which
  // separates search paths. The error of an address without a name says which symbols DbgHelp
  // loaded.
  [[nodiscard]] Result<FoundSymbol> Find(HANDLE image, const std::wstring& path, std::uint32_t rva,
                                         std::wstring_view pdb_folder);

 private:
  struct State;
  explicit SymbolSession(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
