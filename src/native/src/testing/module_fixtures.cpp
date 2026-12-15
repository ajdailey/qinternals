#include "qi/native/testing/module_fixtures.h"

#include <windows.h>

#include <bit>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <utility>

#include "process_info.h"

namespace qi::native::testing {
namespace {

// The low bits LoadLibraryExW sets in the HMODULE of a resource or data mapping.
constexpr std::uintptr_t kMappingFlags = 0x3;

[[nodiscard]] DWORD FlagsOf(LoadAs as) noexcept {
  switch (as) {
    case LoadAs::kModule:
      return 0;
    case LoadAs::kNoReferences:
      return DONT_RESOLVE_DLL_REFERENCES;
    case LoadAs::kImageResource:
      return LOAD_LIBRARY_AS_IMAGE_RESOURCE;
  }
  return 0;
}

}  // namespace

Result<LoadedModule> LoadedModule::Load(const std::wstring& path, LoadAs as) {
  HMODULE module = LoadLibraryExW(path.c_str(), nullptr, FlagsOf(as));
  if (module == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"LoadLibraryExW(" + path + L")"));
  }
  return LoadedModule(module);
}

LoadedModule::LoadedModule(LoadedModule&& other) noexcept
    : module_(std::exchange(other.module_, nullptr)) {}

LoadedModule::~LoadedModule() {
  if (module_ != nullptr) {
    static_cast<void>(FreeLibrary(static_cast<HMODULE>(module_)));
  }
}

std::uint64_t LoadedModule::base() const noexcept {
  return static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(module_) & ~kMappingFlags);
}

Result<std::wstring> ExecutableFolder() {
  Result<std::wstring> path = ModuleFileName(nullptr);
  if (!path) {
    return std::unexpected(path.error());
  }
  return std::filesystem::path(*path).parent_path().wstring();
}

}  // namespace qi::native::testing
