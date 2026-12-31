#include "symbol_session.h"

#include <wil/resource.h>
#include <windows.h>
// dbghelp.h needs windows.h first.
#include <dbghelp.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "feedback_call.h"
#include "kits_feedback_redirect.h"
#include "pinned_file.h"
#include "process_info.h"
#include "qi/native/folders.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/native/text.h"
#include "symbol_dll_pins.h"

namespace qi::native {
namespace {

// No dialog, no symbol server, no _NT_SYMBOL_PATH, and not the PDB path an image records, which can
// name a share.
constexpr DWORD kOptions = SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS |
                           SYMOPT_IGNORE_NT_SYMPATH | SYMOPT_DISABLE_SYMSRV_AUTODETECT |
                           SYMOPT_IGNORE_CVREC;

// GetLastError, read before anything else runs; never ERROR_SUCCESS.
[[nodiscard]] DWORD LastCode() noexcept {
  const DWORD error = GetLastError();
  return error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
}

// A DLL of the folder and the hash it must have.
struct PinnedDll {
  std::wstring_view name;
  std::wstring_view sha256;
};

// Loads `dll` from `folder` by full path, its imports from System32 only, and reads the path back.
// The file is the pinned one, held unchangeable across the load.
[[nodiscard]] Result<wil::unique_hmodule> LoadFrom(const HeldDirectory& folder,
                                                   const PinnedDll& dll) {
  const std::wstring path = folder.Child(dll.name);
  const Result<PinnedFile> file = PinnedFile::Open(path, dll.sha256);
  if (!file) {
    return std::unexpected(file.error());
  }
  // `file` is held across this call: released before it, the file could be replaced between the
  // hash and the load.
  wil::unique_hmodule loaded(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!loaded) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, std::format(L"LoadLibraryExW({})", path)));
  }
  const Result<std::wstring> from = ModuleFileName(loaded.get());
  if (!from) {
    return std::unexpected(from.error());
  }
  if (!EqualsIgnoringCase(*from, path)) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_DLL, std::format(L"LoadLibraryExW({}) loaded {}", path, *from)));
  }
  return loaded;
}

// The functions of the loaded dbghelp.dll; the types only come from dbghelp.h, so nothing links
// dbghelp.lib.
struct Functions {
  decltype(&SymSetOptions) set_options = nullptr;
  decltype(&SymInitializeW) initialize = nullptr;
  decltype(&SymCleanup) cleanup = nullptr;
  decltype(&SymSetSearchPathW) set_search_path = nullptr;
  decltype(&SymLoadModuleExW) load_module = nullptr;
  decltype(&SymUnloadModule64) unload_module = nullptr;
  decltype(&SymGetModuleInfoW64) module_info = nullptr;
  decltype(&SymFromAddrW) from_address = nullptr;
};

// Sets `function` to the export `name`.
template <typename Function>
[[nodiscard]] Result<void> Resolve(HMODULE module, const char* name, Function& function) {
  const FARPROC address = GetProcAddress(module, name);
  if (address == nullptr) {
    const DWORD error = GetLastError();
    const std::string text(name);
    return std::unexpected(Error::Win32(
        error, std::format(L"dbghelp.dll!{}", std::wstring(text.begin(), text.end()))));
  }
  function = reinterpret_cast<Function>(reinterpret_cast<void (*)()>(address));
  return {};
}

[[nodiscard]] Result<Functions> ResolveFunctions(HMODULE module) {
  Functions f;
  return Resolve(module, "SymSetOptions", f.set_options)
      .and_then([&] { return Resolve(module, "SymInitializeW", f.initialize); })
      .and_then([&] { return Resolve(module, "SymCleanup", f.cleanup); })
      .and_then([&] { return Resolve(module, "SymSetSearchPathW", f.set_search_path); })
      .and_then([&] { return Resolve(module, "SymLoadModuleExW", f.load_module); })
      .and_then([&] { return Resolve(module, "SymUnloadModule64", f.unload_module); })
      .and_then([&] { return Resolve(module, "SymGetModuleInfoW64", f.module_info); })
      .and_then([&] { return Resolve(module, "SymFromAddrW", f.from_address); })
      .transform([&] { return f; });
}

[[nodiscard]] std::wstring_view TypeName(SYM_TYPE type) noexcept {
  switch (type) {
    case SymNone:
      return L"none";
    case SymPdb:
      return L"PDB";
    case SymDia:
      return L"DIA";
    case SymExport:
      return L"exports";
    case SymDeferred:
      return L"deferred";
    default:
      return L"other";
  }
}

// What DbgHelp loaded for an image, for an error: its SYM_TYPE and the PDB.
[[nodiscard]] std::wstring Describe(const IMAGEHLP_MODULEW64& module) {
  const std::wstring_view pdb(std::data(module.LoadedPdbName));
  return std::format(L"symbol type {} ({}), PDB {}", TypeName(module.SymType),
                     static_cast<int>(module.SymType),
                     pdb.empty() ? std::wstring_view(L"none") : pdb);
}

[[nodiscard]] SymbolSource SourceOf(SYM_TYPE type) noexcept {
  switch (type) {
    case SymPdb:
    case SymDia:
      return SymbolSource::kPdb;
    case SymExport:
      return SymbolSource::kExports;
    default:
      return SymbolSource::kOther;
  }
}

}  // namespace

struct SymbolSession::State {
  State() = default;
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;
  ~State() {
    if (initialized) {
      static_cast<void>(functions.cleanup(Session()));
    }
  }

  // The session's identifier: any unique value, since no process is attached to it.
  [[nodiscard]] HANDLE Session() noexcept { return static_cast<HANDLE>(this); }

  // dbghelp.dll reads the feedback setting in its first SymInitializeW after it is loaded, and only
  // there, so the redirect covers this call alone.
  [[nodiscard]] Result<void> Initialize(KitsFeedback feedback) {
    Result<void> done =
        CallHidingFeedback(feedback, &LocalMachineRedirect::Set, [this]() -> Result<void> {
          // An explicit search path: with null, DbgHelp searches the current folder. Find sets its
          // own.
          if (functions.initialize(Session(), L"", FALSE) == 0) {
            const DWORD error = LastCode();
            return std::unexpected(Error::Win32(error, L"SymInitializeW"));
          }
          return {};
        });
    initialized = done.has_value();
    return done;
  }

  // Unloaded after dbghelp.dll, which can hold its functions.
  wil::unique_hmodule msdia;
  wil::unique_hmodule dbghelp;
  Functions functions;
  bool initialized = false;
};

Result<SymbolSession> SymbolSession::Open(const std::wstring& folder, KitsFeedback feedback) {
  // Held across the loads, with its links followed: no folder on the way can be renamed.
  const Result<HeldDirectory> held = HeldDirectory::Open(folder, FinalPath::kFollow);
  if (!held) {
    return std::unexpected(held.error());
  }
  // A damaged DLL fails the load instead of showing the system's error dialog.
  DWORD previous = 0;
  if (SetThreadErrorMode(SEM_FAILCRITICALERRORS, &previous) == 0) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, L"SetThreadErrorMode"));
  }
  const auto restore = wil::scope_exit(
      [previous]() noexcept { static_cast<void>(SetThreadErrorMode(previous, nullptr)); });

  auto state = std::make_unique<State>();
  const auto load = [&held](const PinnedDll& pinned, wil::unique_hmodule& dll) -> Result<void> {
    Result<wil::unique_hmodule> loaded = LoadFrom(*held, pinned);
    if (!loaded) {
      return std::unexpected(loaded.error());
    }
    dll = *std::move(loaded);
    return {};
  };
  const Result<void> loaded =
      load({.name = kMsDiaFile, .sha256 = kMsDiaSha256}, state->msdia).and_then([&] {
        return load({.name = kDbgHelpFile, .sha256 = kDbgHelpSha256}, state->dbghelp);
      });
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  const Result<Functions> functions = ResolveFunctions(state->dbghelp.get());
  if (!functions) {
    return std::unexpected(functions.error());
  }
  state->functions = *functions;
  static_cast<void>(state->functions.set_options(kOptions));
  if (const Result<void> initialized = state->Initialize(feedback); !initialized) {
    return std::unexpected(initialized.error());
  }
  return SymbolSession(std::move(state));
}

SymbolSession::SymbolSession(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
SymbolSession::SymbolSession(SymbolSession&& other) noexcept = default;
SymbolSession& SymbolSession::operator=(SymbolSession&& other) noexcept = default;
SymbolSession::~SymbolSession() = default;

Result<FoundSymbol> SymbolSession::Find(HANDLE image, const std::wstring& path, std::uint32_t rva,
                                        std::wstring_view pdb_folder) {
  std::wstring search = FolderOf(path);
  for (const std::wstring_view folder : {std::wstring_view(search), pdb_folder}) {
    if (folder.contains(L';')) {
      return std::unexpected(Error::Win32(
          ERROR_BAD_PATHNAME, std::format(L"{}: ';' separates symbol search paths", folder)));
    }
  }
  if (!pdb_folder.empty()) {
    search.append(L";").append(pdb_folder);
  }
  const Functions& f = state_->functions;
  const HANDLE session = state_->Session();
  if (f.set_search_path(session, search.c_str()) == 0) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, L"SymSetSearchPathW"));
  }
  const DWORD64 base = f.load_module(session, image, path.c_str(), nullptr, 0, 0, nullptr, 0);
  if (base == 0) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, std::format(L"SymLoadModuleExW({})", path)));
  }
  const auto unload = wil::scope_exit(
      [&f, session, base]() noexcept { static_cast<void>(f.unload_module(session, base)); });

  IMAGEHLP_MODULEW64 module{};
  module.SizeOfStruct = sizeof(module);
  if (f.module_info(session, base, &module) == 0) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, std::format(L"SymGetModuleInfoW64({})", path)));
  }

  // SYMBOL_INFOW ends in the first character of the name; operator new aligns the buffer for it.
  std::vector<std::byte> buffer(sizeof(SYMBOL_INFOW) +
                                (std::size_t{MAX_SYM_NAME} * sizeof(wchar_t)));
  auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(buffer.data());
  symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
  symbol->MaxNameLen = MAX_SYM_NAME;
  DWORD64 offset = 0;
  if (f.from_address(session, base + rva, &offset, symbol) == 0) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(
        error, std::format(L"SymFromAddrW({}+0x{:X}), {}", path, rva, Describe(module))));
  }
  FoundSymbol found{
      .offset = offset, .source = SourceOf(module.SymType), .pdb = std::data(module.LoadedPdbName)};
  found.name.resize(std::min<std::size_t>(symbol->NameLen, MAX_SYM_NAME));
  std::memcpy(found.name.data(), &buffer.at(offsetof(SYMBOL_INFOW, Name)),
              found.name.size() * sizeof(wchar_t));
  return found;
}

}  // namespace qi::native
