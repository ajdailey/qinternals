#include <windows.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>

#include "layouts/layout_readers.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "nt/ntdll.h"
#include "qi/native/testing/module_fixtures.h"
#include "qi/native/windows_build.h"
#include "remote_memory.h"

namespace qi::native::testing {
namespace {

using layouts::ProcessWidth;

constexpr std::size_t kMaxLinks = 4096;

// LdrLockLoaderLock and LdrUnlockLoaderLock, from the System Informer NT headers (phnt, MIT).
using LdrLockLoaderLockFn = NTSTATUS(NTAPI*)(ULONG flags, ULONG* disposition, void** cookie);
using LdrUnlockLoaderLockFn = NTSTATUS(NTAPI*)(ULONG flags, void* cookie);

// The loader lock, held for the scope.
class LoaderLock {
 public:
  // Nullopt when ntdll lacks the exports or the lock call fails.
  [[nodiscard]] static std::optional<LoaderLock> Take() noexcept {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto* lock =
        ntdll != nullptr
            ? reinterpret_cast<LdrLockLoaderLockFn>(GetProcAddress(ntdll, "LdrLockLoaderLock"))
            : nullptr;
    auto* unlock =
        ntdll != nullptr
            ? reinterpret_cast<LdrUnlockLoaderLockFn>(GetProcAddress(ntdll, "LdrUnlockLoaderLock"))
            : nullptr;
    void* cookie = nullptr;
    if (lock == nullptr || unlock == nullptr || lock(0, nullptr, &cookie) < 0) {
      return std::nullopt;
    }
    return LoaderLock(unlock, cookie);
  }

  LoaderLock(LoaderLock&& other) noexcept
      : unlock_(other.unlock_), cookie_(std::exchange(other.cookie_, nullptr)) {}
  LoaderLock& operator=(LoaderLock&&) = delete;
  LoaderLock(const LoaderLock&) = delete;
  LoaderLock& operator=(const LoaderLock&) = delete;
  ~LoaderLock() {
    if (cookie_ != nullptr) {
      static_cast<void>(unlock_(0, cookie_));
    }
  }

 private:
  LoaderLock(LdrUnlockLoaderLockFn unlock, void* cookie) noexcept
      : unlock_(unlock), cookie_(cookie) {}

  LdrUnlockLoaderLockFn unlock_;
  void* cookie_;
};

// The native loader row and the PEB of `process`.
struct LoaderAccess {
  const layouts::PebLoaderOffsets* offsets = nullptr;
  std::uint64_t peb = 0;
};

[[nodiscard]] Result<LoaderAccess> AccessOf(HANDLE process) {
  const Result<WindowsBuild> build = QueryWindowsBuild();
  if (!build) {
    return std::unexpected(build.error());
  }
  const auto* row = layouts::FindRow(layouts::PebLoaderRows(), build->build, ProcessWidth::k64);
  if (row == nullptr) {
    return std::unexpected(Error::Win32(ERROR_NOT_SUPPORTED, L"no PEB loader layout row"));
  }
  Result<std::uint64_t> peb = layouts::PebOfWidth(process, ProcessWidth::k64);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  return LoaderAccess{.offsets = &row->offsets, .peb = *peb};
}

}  // namespace

Result<UnlinkedModule> UnlinkedModule::Unlink(std::uint64_t base) {
  Result<LoaderAccess> access = AccessOf(GetCurrentProcess());
  if (!access) {
    return std::unexpected(access.error());
  }
  const std::optional<LoaderLock> lock = LoaderLock::Take();
  if (!lock) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll!LdrLockLoaderLock"));
  }
  const DirectCalls calls;
  const ProcessRemoteMemory memory(GetCurrentProcess(), calls);
  Result<layouts::LoaderEntry> entry =
      layouts::FindLoaderEntry(memory, access->peb, *access->offsets, ProcessWidth::k64, base);
  if (!entry) {
    return std::unexpected(entry.error());
  }
  auto* links = std::bit_cast<LIST_ENTRY*>(static_cast<std::uintptr_t>(entry->address));
  links->Blink->Flink = links->Flink;
  links->Flink->Blink = links->Blink;
  return UnlinkedModule(links);
}

UnlinkedModule::UnlinkedModule(UnlinkedModule&& other) noexcept
    : links_(std::exchange(other.links_, nullptr)) {}

UnlinkedModule::~UnlinkedModule() {
  if (links_ == nullptr) {
    return;
  }
  // The entry's own links still name its neighbors. Without the lock, or when the neighbors no
  // longer link to each other (a module loaded or unloaded between them), it stays unlinked.
  if (const std::optional<LoaderLock> lock = LoaderLock::Take()) {
    auto* links = static_cast<LIST_ENTRY*>(links_);
    if (links->Blink->Flink == links->Flink && links->Flink->Blink == links->Blink) {
      links->Blink->Flink = links;
      links->Flink->Blink = links;
    }
  }
}

Result<void> LinkLastEntryBack(void* process) {
  Result<LoaderAccess> access = AccessOf(process);
  if (!access) {
    return std::unexpected(access.error());
  }
  const DirectCalls calls;
  const ProcessRemoteMemory memory(process, calls);
  Result<layouts::LoaderList> list = layouts::ReadLoaderList(
      memory, access->peb, *access->offsets, ProcessWidth::k64, {.links = kMaxLinks});
  if (!list) {
    return std::unexpected(list.error());
  }
  if (list->end != layouts::LoaderWalkEnd::kComplete || list->entries.size() < 2) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"no whole loader list to link back"));
  }
  const std::uint64_t second = list->entries.at(1).address;
  SIZE_T written = 0;
  if (WriteProcessMemory(
          process, std::bit_cast<void*>(static_cast<std::uintptr_t>(list->entries.back().address)),
          &second, sizeof(second), &written) == 0 ||
      written != sizeof(second)) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"WriteProcessMemory(Flink)"));
  }
  return {};
}

}  // namespace qi::native::testing
