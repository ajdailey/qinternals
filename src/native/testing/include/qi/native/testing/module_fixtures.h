#pragma once

#include <cstdint>
#include <string>

#include "qi/common/expected.h"

// Module fixtures for the tests of the module snapshot: modules this process loads, an unlinked
// loader entry, and a loader list that never returns to its head. Linked by test executables only
// (qi::native_testing).
namespace qi::native::testing {

// How LoadedModule::Load maps a module.
enum class LoadAs : std::uint8_t {
  kModule,         // LoadLibraryExW with no flags: a loaded module.
  kNoReferences,   // DONT_RESOLVE_DLL_REFERENCES: in the loader list, imports not resolved.
  kImageResource,  // LOAD_LIBRARY_AS_IMAGE_RESOURCE: an image mapped not executable, in no list.
};

// A module this process mapped, freed (FreeLibrary) on destruction.
class LoadedModule {
 public:
  // Fails with LoadLibraryExW's error.
  [[nodiscard]] static Result<LoadedModule> Load(const std::wstring& path, LoadAs as);

  LoadedModule(LoadedModule&& other) noexcept;
  LoadedModule& operator=(LoadedModule&&) = delete;
  LoadedModule(const LoadedModule&) = delete;
  LoadedModule& operator=(const LoadedModule&) = delete;
  ~LoadedModule();

  // The base of the mapping: the HMODULE without the bits a resource mapping sets.
  [[nodiscard]] std::uint64_t base() const noexcept;

 private:
  explicit LoadedModule(void* module) noexcept : module_(module) {}

  void* module_;  // The HMODULE; null after a move.
};

// A module of this process whose entry is out of InLoadOrderModuleList, as a module that unlinks
// itself leaves it, until this object relinks it. Only the load-order links change, under the
// loader lock; the module stays mapped and in the other lists. The relink checks that the entry's
// neighbors still link to each other, and leaves the entry unlinked when they do not.
class UnlinkedModule {
 public:
  // Fails where no 64-bit loader row covers the build, ntdll lacks the loader lock exports, or
  // the list has no entry at `base`.
  [[nodiscard]] static Result<UnlinkedModule> Unlink(std::uint64_t base);

  UnlinkedModule(UnlinkedModule&& other) noexcept;
  UnlinkedModule& operator=(UnlinkedModule&&) = delete;
  UnlinkedModule(const UnlinkedModule&) = delete;
  UnlinkedModule& operator=(const UnlinkedModule&) = delete;
  ~UnlinkedModule();

 private:
  explicit UnlinkedModule(void* links) noexcept : links_(links) {}

  void* links_;  // The entry's InLoadOrderLinks (a LIST_ENTRY); null after a move.
};

// Writes the Flink of the last entry of `process`'s native InLoadOrderModuleList to name its
// second entry, so the list never returns to its head. `process` (a HANDLE) needs PROCESS_VM_READ,
// PROCESS_VM_WRITE and PROCESS_VM_OPERATION, and must not use its loader list again: the tests
// run it on an idle child they then terminate.
[[nodiscard]] Result<void> LinkLastEntryBack(void* process);

// The folder of the running executable, where qi_add_test_dll puts the fixture DLLs.
[[nodiscard]] Result<std::wstring> ExecutableFolder();

}  // namespace qi::native::testing
