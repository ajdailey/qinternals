#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/found_symbol.h"

namespace qi::native {

// The symbol DLLs shipped beside the programs.
inline constexpr std::wstring_view kDbgHelpFile = L"dbghelp.dll";
inline constexpr std::wstring_view kMsDiaFile = L"msdia140.dll";  // Reads PDBs for dbghelp.dll.

// The folder of the two symbol DLLs and the first RT_VERSION resource of each, empty where it has
// none.
struct SymbolDlls {
  std::wstring folder{};  // The final path of the one given, its links followed.
  std::vector<std::byte> dbghelp_version{};
  std::vector<std::byte> msdia_version{};
};

// Checks the two DLLs in `folder` against the hashes pinned at build time and reads their versions.
// Loads neither: each is mapped as a resource, so none of its code runs. Blocks on file reads.
[[nodiscard]] Result<SymbolDlls> ReadSymbolDlls(const std::wstring& folder);

// The symbol engine's state (enrich::SymbolEngine), for About, qi --version and Save Diagnostics.
struct SymbolEngineInfo {
  std::wstring folder{};           // Holds the two DLLs.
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

}  // namespace qi::native
