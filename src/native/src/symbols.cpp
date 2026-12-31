#include "qi/native/symbols.h"

#include <wil/resource.h>
#include <windows.h>

#include <bit>
#include <cstdint>
#include <expected>
#include <format>
#include <span>

#include "pinned_file.h"
#include "process_info.h"
#include "qi/native/folders.h"
#include "symbol_dll_pins.h"

namespace qi::native {
namespace {

constexpr WORD kRtVersion = 16;         // RT_VERSION
constexpr WORD kVersionResourceId = 1;  // VS_VERSION_INFO

// GetLastError, read before anything else runs; never ERROR_SUCCESS.
[[nodiscard]] DWORD LastCode() noexcept {
  const DWORD error = GetLastError();
  return error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
}

// An integer resource type or name, carried in a pointer as MAKEINTRESOURCEW does.
[[nodiscard]] LPCWSTR IntResource(WORD id) noexcept {
  return std::bit_cast<LPCWSTR>(static_cast<std::uintptr_t>(id));
}

[[nodiscard]] std::vector<std::byte> VersionResource(HMODULE module) {
  // HRSRC and the HGLOBAL from LoadResource point into the loaded image: nothing to release.
  const HRSRC info =
      FindResourceW(module, IntResource(kVersionResourceId), IntResource(kRtVersion));
  const HGLOBAL data = info != nullptr ? LoadResource(module, info) : nullptr;
  const void* bytes = data != nullptr ? LockResource(data) : nullptr;
  if (bytes == nullptr) {
    return {};
  }
  const std::span<const std::byte> resource(static_cast<const std::byte*>(bytes),
                                            SizeofResource(module, info));
  return {resource.begin(), resource.end()};
}

struct PinnedDll {
  std::wstring_view name;
  std::wstring_view sha256;
};

// The version resource of `dll` in `folder`, whose content is the pinned one.
[[nodiscard]] Result<std::vector<std::byte>> VersionOf(const HeldDirectory& folder,
                                                       const PinnedDll& dll) {
  const std::wstring path = folder.Child(dll.name);
  // Held until the version is read, so the bytes read are the bytes hashed.
  const Result<PinnedFile> file = PinnedFile::Open(path, dll.sha256);
  if (!file) {
    return std::unexpected(file.error());
  }
  const wil::unique_hmodule data(
      LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE));
  if (!data) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, std::format(L"LoadLibraryExW({})", path)));
  }
  return VersionResource(data.get());
}

}  // namespace

Result<SymbolDlls> ReadSymbolDlls(const std::wstring& folder) {
  const Result<HeldDirectory> held = HeldDirectory::Open(folder, FinalPath::kFollow);
  if (!held) {
    return std::unexpected(held.error());
  }
  Result<std::vector<std::byte>> msdia =
      VersionOf(*held, {.name = kMsDiaFile, .sha256 = kMsDiaSha256});
  if (!msdia) {
    return std::unexpected(msdia.error());
  }
  Result<std::vector<std::byte>> dbghelp =
      VersionOf(*held, {.name = kDbgHelpFile, .sha256 = kDbgHelpSha256});
  if (!dbghelp) {
    return std::unexpected(dbghelp.error());
  }
  return SymbolDlls{.folder = held->path(),
                    .dbghelp_version = *std::move(dbghelp),
                    .msdia_version = *std::move(msdia)};
}

Result<ImageAddress> ExportAddress(std::wstring_view module, const char* name) {
  const std::wstring module_name(module);
  // Not owned: a module loaded in this process for its life.
  const HMODULE loaded = GetModuleHandleW(module_name.c_str());
  if (loaded == nullptr) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, std::format(L"GetModuleHandleW({})", module)));
  }
  const FARPROC address = GetProcAddress(loaded, name);
  if (address == nullptr) {
    const DWORD error = LastCode();
    return std::unexpected(Error::Win32(error, std::format(L"GetProcAddress({})", module)));
  }
  Result<std::wstring> path = ModuleFileName(loaded);
  if (!path) {
    return std::unexpected(path.error());
  }
  const auto offset =
      std::bit_cast<std::uintptr_t>(address) - std::bit_cast<std::uintptr_t>(loaded);
  return ImageAddress{.image = *std::move(path), .rva = static_cast<std::uint32_t>(offset)};
}

}  // namespace qi::native
