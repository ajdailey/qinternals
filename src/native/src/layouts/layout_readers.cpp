#include "layouts/layout_readers.h"

#include <expected>
#include <format>
#include <optional>
#include <span>
#include <unordered_set>
#include <utility>

#include "nt/query_buffer.h"
#include "process_info.h"
#include "process_memory.h"

namespace qi::native::layouts {
namespace {

// RTL_USER_PROC_PARAMS_NORMALIZED.
constexpr std::uint32_t kParamsNormalized = 0x1U;
// Links FindLoaderEntry follows before giving up.
constexpr std::size_t kMaxFindLinks = 4096;

// A pointer stored at `offset` of a structure copied from a process.
[[nodiscard]] std::optional<std::uint64_t> PointerAt(std::span<const std::byte> bytes,
                                                     std::size_t offset, ProcessWidth width) {
  if (width == ProcessWidth::kWow64) {
    return nt::ReadAt<std::uint32_t>(bytes, offset);
  }
  return nt::ReadAt<std::uint64_t>(bytes, offset);
}

// The text of the UNICODE_STRING at `offset` of a structure copied from `memory`.
[[nodiscard]] Result<std::wstring> TextAt(const RemoteMemory& memory,
                                          std::span<const std::byte> bytes, std::size_t offset,
                                          ProcessWidth width) {
  const std::optional<std::uint16_t> length = nt::ReadAt<std::uint16_t>(bytes, offset);
  const std::optional<std::uint64_t> buffer = PointerAt(bytes, offset + PointerSize(width), width);
  if (!length || !buffer) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"UNICODE_STRING outside the entry"));
  }
  std::wstring text(*length / sizeof(wchar_t), L'\0');
  if (text.empty()) {
    return text;
  }
  Result<void> read = memory.Read(*buffer, std::as_writable_bytes(std::span(text)));
  if (!read) {
    return std::unexpected(read.error());
  }
  return text;
}

// Decodes one loader entry copied from `memory` into `bytes`.
[[nodiscard]] Result<LoaderEntry> DecodeEntry(const RemoteMemory& memory, std::uint64_t address,
                                              std::span<const std::byte> bytes,
                                              const PebLoaderOffsets& offsets, ProcessWidth width) {
  const std::optional<std::uint64_t> dll_base = PointerAt(bytes, offsets.entry_dll_base, width);
  const std::optional<std::uint32_t> size =
      nt::ReadAt<std::uint32_t>(bytes, offsets.entry_size_of_image);
  const std::optional<std::uint32_t> flags = nt::ReadAt<std::uint32_t>(bytes, offsets.entry_flags);
  const std::optional<std::uint64_t> ddag = PointerAt(bytes, offsets.entry_ddag_node, width);
  const std::optional<std::uint64_t> load_time =
      nt::ReadAt<std::uint64_t>(bytes, offsets.entry_load_time);
  const std::optional<std::uint32_t> reason =
      nt::ReadAt<std::uint32_t>(bytes, offsets.entry_load_reason);
  if (!dll_base || !size || !flags || !ddag || !load_time || !reason) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_DATA, L"loader entry field outside entry_size"));
  }
  Result<std::wstring> full_name = TextAt(memory, bytes, offsets.entry_full_name, width);
  if (!full_name) {
    return std::unexpected(full_name.error());
  }
  Result<std::wstring> base_name = TextAt(memory, bytes, offsets.entry_base_name, width);
  if (!base_name) {
    return std::unexpected(base_name.error());
  }
  LoaderEntry entry{.address = address,
                    .dll_base = *dll_base,
                    .size_of_image = *size,
                    .full_name = *std::move(full_name),
                    .base_name = *std::move(base_name),
                    .flags = *flags,
                    .ddag_node = *ddag,
                    .load_time = *load_time,
                    .load_reason = *reason};
  if (entry.ddag_node != 0) {
    Result<std::uint32_t> load_count = ReadUlong(memory, entry.ddag_node + offsets.ddag_load_count);
    if (!load_count) {
      return std::unexpected(load_count.error());
    }
    entry.load_count = *load_count;
  }
  return entry;
}

// Decodes the entries of InLoadOrderModuleList in order until the walk returns to the head,
// `visit` returns true, `max_links` entries are decoded, or a check fails: each link must be new
// and not 0, each entry readable, and its Blink must name the entry before it (the head first);
// at the head, the head's Blink must name the last entry.
template <typename Visit>
[[nodiscard]] Result<LoaderWalkEnd> WalkLoaderEntries(const RemoteMemory& memory, std::uint64_t peb,
                                                      const PebLoaderOffsets& offsets,
                                                      ProcessWidth width, std::size_t max_links,
                                                      Visit visit) {
  Result<std::uint64_t> ldr = ReadPointer(memory, peb + offsets.peb_ldr, width);
  if (!ldr) {
    return std::unexpected(ldr.error());
  }
  const std::uint64_t head = *ldr + offsets.ldr_in_load_order;
  Result<std::uint64_t> first = ReadPointer(memory, head, width);
  if (!first) {
    return std::unexpected(first.error());
  }
  const std::size_t blink_offset = PointerSize(width);
  std::vector<std::byte> bytes(offsets.entry_size);
  std::unordered_set<std::uint64_t> seen;
  std::uint64_t previous = head;
  std::uint64_t link = *first;
  for (std::size_t links = 0; link != head; ++links) {
    if (links == max_links) {
      return LoaderWalkEnd::kTooLong;
    }
    if (link == 0) {
      return LoaderWalkEnd::kChanged;
    }
    if (!seen.insert(link).second) {
      return LoaderWalkEnd::kCycle;
    }
    if (!memory.Read(link, bytes) || PointerAt(bytes, blink_offset, width) != previous) {
      return LoaderWalkEnd::kChanged;
    }
    Result<LoaderEntry> entry = DecodeEntry(memory, link, bytes, offsets, width);
    if (!entry) {
      return LoaderWalkEnd::kChanged;
    }
    if (visit(*std::move(entry))) {
      return LoaderWalkEnd::kStopped;
    }
    previous = link;
    link = PointerAt(bytes, 0, width).value_or(0);  // InLoadOrderLinks.Flink
  }
  Result<std::uint64_t> last = ReadPointer(memory, head + blink_offset, width);
  if (!last || *last != previous) {
    return LoaderWalkEnd::kChanged;
  }
  return LoaderWalkEnd::kComplete;
}

[[nodiscard]] Error BrokenList(LoaderWalkEnd end) {
  return Error::Win32(ERROR_INVALID_DATA, end == LoaderWalkEnd::kCycle
                                              ? L"the loader list holds a cycle"
                                              : L"the loader list changed during the read");
}

}  // namespace

Result<std::uint64_t> PebOfWidth(HANDLE process, ProcessWidth width) {
  Result<std::uint64_t> peb = QueryPebAddress(process, width);
  if (peb && *peb == 0) {
    return std::unexpected(Error::Win32(ERROR_NOT_SUPPORTED, L"process has no PEB of this width"));
  }
  return peb;
}

Result<LoaderList> ReadLoaderList(const RemoteMemory& memory, std::uint64_t peb,
                                  const PebLoaderOffsets& offsets, ProcessWidth width,
                                  std::size_t max_links) {
  LoaderList list;
  Result<LoaderWalkEnd> end =
      WalkLoaderEntries(memory, peb, offsets, width, max_links, [&list](LoaderEntry entry) {
        list.entries.push_back(std::move(entry));
        return false;
      });
  if (!end) {
    return std::unexpected(end.error());
  }
  list.end = *end;
  return list;
}

Result<std::vector<LoaderEntry>> ReadFirstLoaderEntries(const RemoteMemory& memory,
                                                        std::uint64_t peb,
                                                        const PebLoaderOffsets& offsets,
                                                        ProcessWidth width, std::size_t count) {
  Result<LoaderList> list = ReadLoaderList(memory, peb, offsets, width, count);
  if (!list) {
    return std::unexpected(list.error());
  }
  if (list->end == LoaderWalkEnd::kCycle || list->end == LoaderWalkEnd::kChanged) {
    return std::unexpected(BrokenList(list->end));
  }
  return std::move(list->entries);
}

Result<LoaderEntry> FindLoaderEntry(const RemoteMemory& memory, std::uint64_t peb,
                                    const PebLoaderOffsets& offsets, ProcessWidth width,
                                    std::uint64_t dll_base) {
  std::optional<LoaderEntry> found;
  Result<LoaderWalkEnd> end = WalkLoaderEntries(memory, peb, offsets, width, kMaxFindLinks,
                                                [&found, dll_base](LoaderEntry entry) {
                                                  if (entry.dll_base != dll_base) {
                                                    return false;
                                                  }
                                                  found = std::move(entry);
                                                  return true;
                                                });
  if (!end) {
    return std::unexpected(end.error());
  }
  if (*end == LoaderWalkEnd::kCycle || *end == LoaderWalkEnd::kChanged) {
    return std::unexpected(BrokenList(*end));
  }
  if (!found) {
    return std::unexpected(Error::Win32(
        ERROR_NOT_FOUND, std::format(L"no loader entry for the module at 0x{:X}", dll_base)));
  }
  return *std::move(found);
}

Result<std::uint64_t> ReadImageBase(const RemoteMemory& memory, std::uint64_t peb,
                                    const PebLoaderOffsets& offsets, ProcessWidth width) {
  return ReadPointer(memory, peb + offsets.peb_image_base, width);
}

Result<ProcessParameters> ReadProcessParameters(HANDLE process,
                                                const ProcessParametersOffsets& offsets,
                                                ProcessWidth width) {
  Result<std::uint64_t> peb = PebOfWidth(process, width);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  Result<std::uint64_t> parameters =
      ReadProcessPointer(process, *peb + offsets.peb_process_parameters, width);
  if (!parameters) {
    return std::unexpected(parameters.error());
  }
  return ReadProcessParametersAt(process, *parameters, offsets, width);
}

Result<ProcessParameters> ReadProcessParametersAt(HANDLE process, std::uint64_t address,
                                                  const ProcessParametersOffsets& offsets,
                                                  ProcessWidth width) {
  Result<std::uint32_t> flags = ReadProcessUlong(process, address + offsets.flags);
  if (!flags) {
    return std::unexpected(flags.error());
  }
  ProcessParameters result;
  result.normalized = (*flags & kParamsNormalized) != 0;
  const std::uint64_t buffer_base = result.normalized ? 0 : address;
  for (const auto& [offset, text] :
       {std::pair{offsets.current_directory, &result.current_directory},
        std::pair{offsets.image_path_name, &result.image_path_name},
        std::pair{offsets.command_line, &result.command_line}}) {
    Result<std::wstring> value =
        ReadProcessUnicodeString(process, address + offset, width, buffer_base);
    if (!value) {
      return std::unexpected(value.error());
    }
    *text = *std::move(value);
  }
  for (const auto& [offset, pointer] :
       {std::pair{offsets.environment, &result.environment},
        std::pair{offsets.environment_size, &result.environment_size}}) {
    Result<std::uint64_t> value = ReadProcessPointer(process, address + offset, width);
    if (!value) {
      return std::unexpected(value.error());
    }
    *pointer = *value;
  }
  return result;
}

}  // namespace qi::native::layouts
