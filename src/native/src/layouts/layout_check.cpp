#include "layouts/layout_check.h"

#include <wil/resource.h>
#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "layouts/layout_readers.h"
#include "process_info.h"
#include "process_memory.h"
#include "remote_memory.h"

namespace qi::native::layouts {
namespace {

// Loader entries compared; the first ones are the executable and the DLLs it imports.
constexpr std::size_t kCheckedEntries = 8;
// LDR_DATA_TABLE_ENTRY.Flags bits (phnt LDRP_*): InLegacyLists, InIndexes and
// InExceptionTable, set on every listed entry on 26300; MarkedForRemoval, LoadInProgress and
// ProcessAttachFailed, clear on each.
constexpr std::uint32_t kLoaderFlagsSet = 0x40U | 0x80U | 0x200U;
constexpr std::uint32_t kLoaderFlagsClear = 0x2U | 0x1000U | 0x100000U;
// Links of LDR_DDAG_NODE.Modules followed; a node holds one module, or a few in a cycle.
constexpr std::size_t kMaxNodeModules = 64;
// A System32 DLL the QInternals executables do not import, loaded twice to move its load count.
constexpr const wchar_t* kCountedModule = L"psapi.dll";
// LDR_DLL_LOAD_REASON: LoadReasonUnknown (-1), or 0 to LoadReasonPatchImage (9).
constexpr std::uint32_t kLoadReasonUnknown = 0xFFFFFFFFU;
constexpr std::uint32_t kLastLoadReason = 9;
// The loader stamps LoadTime from the system time at timer resolution, which can read earlier
// than the precise process creation time: one second of FILETIME units.
constexpr std::uint64_t kLoadTimeSlack = 10'000'000;
// Module handles asked of K32EnumProcessModulesEx at first; the buffer grows to the count needed.
constexpr std::size_t kInitialModules = 64;
// The first K32GetModuleFileNameExW buffer, in characters, and the longest NT path.
constexpr std::size_t kInitialPathChars = 260;
constexpr std::size_t kMaxPathChars = 32768;
// An environment block is read a page at a time up to this size.
constexpr std::uint64_t kPage = 4096;
constexpr std::uint64_t kMaxEnvironmentBytes = std::uint64_t{16} << 20U;
constexpr const wchar_t* kSystemRoot = L"SystemRoot";
// Calls DocumentedText makes before it reports ERROR_INSUFFICIENT_BUFFER.
constexpr int kTextAttempts = 4;

[[nodiscard]] Error Mismatch(std::wstring what) {
  return Error::Win32(ERROR_INVALID_DATA, std::format(L"layout check: {}", what));
}

// FILETIME is the low then the high 32 bits of a little-endian 64-bit count.
[[nodiscard]] std::uint64_t ToUint64(const FILETIME& time) noexcept {
  static_assert(sizeof(FILETIME) == sizeof(std::uint64_t));
  return std::bit_cast<std::uint64_t>(time);
}

[[nodiscard]] std::wstring_view WithoutTrailingBackslash(std::wstring_view path) noexcept {
  if (path.size() > 1 && path.back() == L'\\') {
    path.remove_suffix(1);
  }
  return path;
}

// The modules of `process` for a row of `width`: the 32-bit list of a WOW64 process.
[[nodiscard]] Result<std::vector<HMODULE>> DocumentedModules(HANDLE process, ProcessWidth width) {
  const DWORD filter = width == ProcessWidth::kWow64 ? LIST_MODULES_32BIT : LIST_MODULES_DEFAULT;
  std::vector<HMODULE> modules(kInitialModules);
  for (;;) {
    const auto bytes = static_cast<DWORD>(modules.size() * sizeof(HMODULE));
    DWORD needed = 0;
    if (K32EnumProcessModulesEx(process, modules.data(), bytes, &needed, filter) == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, L"K32EnumProcessModulesEx"));
    }
    if (needed <= bytes) {
      modules.resize(needed / sizeof(HMODULE));
      return modules;
    }
    modules.assign(needed / sizeof(HMODULE), nullptr);
  }
}

[[nodiscard]] Result<std::wstring> DocumentedModulePath(HANDLE process, HMODULE module) {
  std::wstring path(kInitialPathChars, L'\0');
  for (;;) {
    const DWORD length =
        K32GetModuleFileNameExW(process, module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, L"K32GetModuleFileNameExW"));
    }
    if (length < path.size() - 1) {
      path.resize(length);
      return path;
    }
    if (path.size() >= kMaxPathChars) {
      return std::unexpected(Error::Win32(ERROR_INSUFFICIENT_BUFFER, L"K32GetModuleFileNameExW"));
    }
    path.assign(path.size() * 2, L'\0');
  }
}

[[nodiscard]] Result<std::uint32_t> DocumentedImageSize(HANDLE process, HMODULE module) {
  MODULEINFO info{};
  if (K32GetModuleInformation(process, module, &info, sizeof(info)) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"K32GetModuleInformation"));
  }
  return info.SizeOfImage;
}

// Whether the DDAG node of `entry` lists the entry in its Modules list.
[[nodiscard]] Result<bool> NodeListsEntry(HANDLE process, const PebLoaderOffsets& offsets,
                                          ProcessWidth width, const LoaderEntry& entry) {
  const std::uint64_t head = entry.ddag_node + offsets.ddag_modules;
  const std::uint64_t link_of_entry = entry.address + offsets.entry_node_module_link;
  Result<std::uint64_t> link = ReadProcessPointer(process, head, width);
  for (std::size_t links = 0; link && *link != head && *link != 0 && links < kMaxNodeModules;
       ++links) {
    if (*link == link_of_entry) {
      return true;
    }
    link = ReadProcessPointer(process, *link, width);  // LIST_ENTRY.Flink
  }
  if (!link) {
    return std::unexpected(link.error());
  }
  return false;
}

// Compares one loader entry with the documented values of its module.
[[nodiscard]] Result<void> CheckEntry(HANDLE process, const PebLoaderOffsets& offsets,
                                      ProcessWidth width, const LoaderEntry& entry,
                                      std::uint64_t created, std::uint64_t now) {
  const auto module = std::bit_cast<HMODULE>(static_cast<std::uintptr_t>(entry.dll_base));
  Result<std::wstring> path = DocumentedModulePath(process, module);
  if (!path) {
    return std::unexpected(path.error());
  }
  if (!EqualsIgnoringCase(entry.full_name, *path)) {
    return std::unexpected(
        Mismatch(std::format(L"full name '{}', expected '{}'", entry.full_name, *path)));
  }
  if (!EqualsIgnoringCase(entry.base_name, FileNamePart(*path))) {
    return std::unexpected(Mismatch(std::format(L"base name '{}' of {}", entry.base_name, *path)));
  }
  Result<std::uint32_t> size = DocumentedImageSize(process, module);
  if (!size) {
    return std::unexpected(size.error());
  }
  if (entry.size_of_image != *size) {
    return std::unexpected(
        Mismatch(std::format(L"size {} of {}, expected {}", entry.size_of_image, *path, *size)));
  }
  if (!PlausibleLoaderFlags(entry.flags)) {
    return std::unexpected(Mismatch(std::format(L"flags 0x{:X} of {}", entry.flags, *path)));
  }
  if (entry.ddag_node == 0 || entry.load_count == 0) {
    return std::unexpected(Mismatch(std::format(L"DDAG node 0x{:X}, load count {} of {}",
                                                entry.ddag_node, entry.load_count, *path)));
  }
  Result<bool> listed = NodeListsEntry(process, offsets, width, entry);
  if (!listed) {
    return std::unexpected(listed.error());
  }
  if (!*listed) {
    return std::unexpected(Mismatch(
        std::format(L"DDAG node 0x{:X} does not list the entry of {}", entry.ddag_node, *path)));
  }
  if (entry.load_time + kLoadTimeSlack < created || entry.load_time > now + kLoadTimeSlack) {
    return std::unexpected(Mismatch(
        std::format(L"load time {} of {}, process created {}", entry.load_time, *path, created)));
  }
  if (entry.load_reason > kLastLoadReason && entry.load_reason != kLoadReasonUnknown) {
    return std::unexpected(
        Mismatch(std::format(L"load reason {} of {}", entry.load_reason, *path)));
  }
  return {};
}

// The environment block at `address`, read a page at a time through its terminating empty entry.
[[nodiscard]] Result<std::wstring> ReadEnvironmentBlock(HANDLE process, std::uint64_t address) {
  if (address == 0 || address % sizeof(wchar_t) != 0) {
    return std::unexpected(Mismatch(std::format(L"environment at 0x{:X}", address)));
  }
  std::wstring block;
  for (std::uint64_t next = address; next - address < kMaxEnvironmentBytes;) {
    const std::uint64_t page_end = (next / kPage + 1) * kPage;
    std::wstring chunk(static_cast<std::size_t>((page_end - next) / sizeof(wchar_t)), L'\0');
    if (Result<void> read =
            ReadProcessBytes(process, next, std::as_writable_bytes(std::span(chunk)));
        !read) {
      return std::unexpected(read.error());
    }
    block += chunk;
    next = page_end;
    // An empty block is one null; otherwise the block ends at the first empty entry.
    if (block.front() == L'\0') {
      return block.substr(0, 1);
    }
    if (const std::size_t end = block.find(std::wstring_view(L"\0\0", 2));
        end != std::wstring::npos) {
      block.resize(end + 2);
      return block;
    }
  }
  return std::unexpected(Mismatch(L"environment block over 16 MiB"));
}

// Whether `block` has an entry `name`=`value`, the name compared ignoring case.
[[nodiscard]] bool HoldsEntry(std::wstring_view block, std::wstring_view name,
                              std::wstring_view value) noexcept {
  while (!block.empty() && block.front() != L'\0') {
    const std::wstring_view entry = block.substr(0, block.find(L'\0'));
    if (entry.size() == name.size() + 1 + value.size() && entry.at(name.size()) == L'=' &&
        EqualsIgnoringCase(entry.substr(0, name.size()), name) &&
        entry.substr(name.size() + 1) == value) {
      return true;
    }
    block.remove_prefix(std::min(block.size(), entry.size() + 1));
  }
  return false;
}

// kCountedModule, loaded from System32 with one more reference.
[[nodiscard]] Result<wil::unique_hmodule> LoadCountedModule() {
  wil::unique_hmodule module(LoadLibraryExW(kCountedModule, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!module) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"LoadLibraryExW({})", kCountedModule)));
  }
  return module;
}

// The end of the region of committed pages with one protection that holds `address`
// (VirtualQueryEx).
[[nodiscard]] Result<std::uint64_t> RegionEnd(HANDLE process, std::uint64_t address) {
  MEMORY_BASIC_INFORMATION region{};
  if (VirtualQueryEx(process, std::bit_cast<const void*>(static_cast<std::uintptr_t>(address)),
                     &region, sizeof(region)) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"VirtualQueryEx"));
  }
  return std::bit_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;
}

// The text of a call that, like GetCurrentDirectoryW, returns the size it needs (terminator
// included) when the buffer is too small. The value can grow between the calls, so a call that
// still does not fit is retried.
template <typename Call>
[[nodiscard]] Result<std::wstring> DocumentedText(const wchar_t* operation, Call call) {
  for (int attempt = 0; attempt < kTextAttempts; ++attempt) {
    std::wstring text(call(nullptr, 0), L'\0');
    const DWORD length = text.empty() ? 0 : call(text.data(), static_cast<DWORD>(text.size()));
    if (length == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, operation));
    }
    if (length < text.size()) {
      text.resize(length);
      return text;
    }
  }
  return std::unexpected(Error::Win32(ERROR_INSUFFICIENT_BUFFER, operation));
}

}  // namespace

Result<DocumentedProcess> ThisProcess() {
  Result<std::wstring> image = ModuleFileName(nullptr);
  if (!image) {
    return std::unexpected(image.error());
  }
  Result<std::wstring> directory = DocumentedText(
      L"GetCurrentDirectoryW",
      [](wchar_t* buffer, DWORD size) { return GetCurrentDirectoryW(size, buffer); });
  if (!directory) {
    return std::unexpected(directory.error());
  }
  Result<std::wstring> system_root =
      DocumentedText(L"GetEnvironmentVariableW(SystemRoot)", [](wchar_t* buffer, DWORD size) {
        return GetEnvironmentVariableW(kSystemRoot, buffer, size);
      });
  if (!system_root) {
    return std::unexpected(system_root.error());
  }
  return DocumentedProcess{.image_path = *std::move(image),
                           .command_line = GetCommandLineW(),
                           .current_directory = *std::move(directory),
                           .system_root = *std::move(system_root)};
}

Result<void> CheckLoadCountInThisProcess(const PebLoaderOffsets& offsets) {
  Result<wil::unique_hmodule> first = LoadCountedModule();
  if (!first) {
    return std::unexpected(first.error());
  }
  const auto base = static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(first->get()));
  const DirectCalls calls;
  const ProcessRemoteMemory memory(GetCurrentProcess(), calls);
  Result<std::uint64_t> peb = PebOfWidth(GetCurrentProcess(), ProcessWidth::k64);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  Result<LoaderEntry> before = FindLoaderEntry(memory, *peb, offsets, ProcessWidth::k64, base);
  if (!before) {
    return std::unexpected(before.error());
  }
  Result<wil::unique_hmodule> second = LoadCountedModule();
  if (!second) {
    return std::unexpected(second.error());
  }
  Result<LoaderEntry> after = FindLoaderEntry(memory, *peb, offsets, ProcessWidth::k64, base);
  if (!after) {
    return std::unexpected(after.error());
  }
  if (after->load_count != before->load_count + 1) {
    return std::unexpected(
        Mismatch(std::format(L"load count of {} {} after a second load, {} before", kCountedModule,
                             after->load_count, before->load_count)));
  }
  return {};
}

bool PlausibleLoaderFlags(std::uint32_t flags) noexcept {
  return (flags & kLoaderFlagsSet) == kLoaderFlagsSet && (flags & kLoaderFlagsClear) == 0;
}

Result<void> CheckPebLoaderRow(HANDLE process, const PebLoaderOffsets& offsets, ProcessWidth width,
                               std::wstring_view image_path) {
  Result<std::uint64_t> peb = PebOfWidth(process, width);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  const DirectCalls calls;
  const ProcessRemoteMemory memory(process, calls);
  Result<std::vector<LoaderEntry>> entries =
      ReadFirstLoaderEntries(memory, *peb, offsets, width, kCheckedEntries);
  if (!entries) {
    return std::unexpected(entries.error());
  }
  Result<std::uint64_t> image_base = ReadImageBase(memory, *peb, offsets, width);
  if (!image_base) {
    return std::unexpected(image_base.error());
  }
  if (entries->empty() || entries->front().dll_base != *image_base ||
      !EqualsIgnoringCase(entries->front().full_name, image_path)) {
    return std::unexpected(Mismatch(
        std::format(L"the first loader entry is not {} at 0x{:X}", image_path, *image_base)));
  }
  Result<std::vector<HMODULE>> modules = DocumentedModules(process, width);
  if (!modules) {
    return std::unexpected(modules.error());
  }
  FILETIME creation{};
  FILETIME exit{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(process, &creation, &exit, &kernel, &user) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetProcessTimes"));
  }
  FILETIME now{};
  GetSystemTimePreciseAsFileTime(&now);
  for (const LoaderEntry& entry : *entries) {
    const auto module = std::bit_cast<HMODULE>(static_cast<std::uintptr_t>(entry.dll_base));
    if (std::ranges::find(*modules, module) == modules->end()) {
      return std::unexpected(Mismatch(
          std::format(L"0x{:X} ({}) is not a listed module", entry.dll_base, entry.base_name)));
    }
    if (Result<void> checked =
            CheckEntry(process, offsets, width, entry, ToUint64(creation), ToUint64(now));
        !checked) {
      return checked;
    }
  }
  return {};
}

Result<void> CheckProcessParametersRow(HANDLE process, const ProcessParametersOffsets& offsets,
                                       ProcessWidth width, const DocumentedProcess& expected) {
  Result<ProcessParameters> parameters = ReadProcessParameters(process, offsets, width);
  if (!parameters) {
    return std::unexpected(parameters.error());
  }
  if (!parameters->normalized) {
    return std::unexpected(Mismatch(L"the parameters block is not normalized"));
  }
  if (parameters->command_line != expected.command_line) {
    return std::unexpected(Mismatch(std::format(L"command line '{}', expected '{}'",
                                                parameters->command_line, expected.command_line)));
  }
  if (!EqualsIgnoringCase(parameters->image_path_name, expected.image_path)) {
    return std::unexpected(Mismatch(std::format(L"image path '{}', expected '{}'",
                                                parameters->image_path_name, expected.image_path)));
  }
  if (!EqualsIgnoringCase(WithoutTrailingBackslash(parameters->current_directory),
                          WithoutTrailingBackslash(expected.current_directory))) {
    return std::unexpected(
        Mismatch(std::format(L"current directory '{}', expected '{}'",
                             parameters->current_directory, expected.current_directory)));
  }
  Result<std::wstring> environment = ReadEnvironmentBlock(process, parameters->environment);
  if (!environment) {
    return std::unexpected(environment.error());
  }
  const std::uint64_t environment_bytes = environment->size() * sizeof(wchar_t);
  if (parameters->environment_size < environment_bytes ||
      parameters->environment_size > kMaxEnvironmentBytes) {
    return std::unexpected(Mismatch(std::format(L"environment size {}, block {} bytes",
                                                parameters->environment_size, environment_bytes)));
  }
  Result<std::uint64_t> region_end = RegionEnd(process, parameters->environment);
  if (!region_end) {
    return std::unexpected(region_end.error());
  }
  if (parameters->environment_size > *region_end - parameters->environment) {
    return std::unexpected(Mismatch(std::format(L"environment size {} past its region end 0x{:X}",
                                                parameters->environment_size, *region_end)));
  }
  if (!HoldsEntry(*environment, kSystemRoot, expected.system_root)) {
    return std::unexpected(
        Mismatch(std::format(L"the environment lacks SystemRoot={}", expected.system_root)));
  }
  return {};
}

}  // namespace qi::native::layouts
