#include "layouts/layout_readers.h"

#include <expected>
#include <format>
#include <optional>
#include <span>
#include <utility>

#include "nt/query_buffer.h"
#include "process_info.h"
#include "process_memory.h"

namespace qi::native::layouts {
namespace {

// RTL_USER_PROC_PARAMS_NORMALIZED.
constexpr std::uint32_t kParamsNormalized = 0x1U;
// Links FindLoaderEntry follows before giving up, so a corrupt list cannot loop forever.
constexpr std::size_t kMaxLoaderLinks = 4096;

// The PEB of `width`; an error when the process has none (a native process read as WOW64).
[[nodiscard]] Result<std::uint64_t> PebAddress(HANDLE process, ProcessWidth width) {
  Result<std::uint64_t> peb = QueryPebAddress(process, width);
  if (peb && *peb == 0) {
    return std::unexpected(Error::Win32(ERROR_NOT_SUPPORTED, L"process has no PEB of this width"));
  }
  return peb;
}

// A pointer stored at `offset` of a structure copied from a process.
[[nodiscard]] std::optional<std::uint64_t> PointerAt(std::span<const std::byte> bytes,
                                                     std::size_t offset, ProcessWidth width) {
  if (width == ProcessWidth::kWow64) {
    return nt::ReadAt<std::uint32_t>(bytes, offset);
  }
  return nt::ReadAt<std::uint64_t>(bytes, offset);
}

// The text of the UNICODE_STRING at `offset` of a structure copied from `process`.
[[nodiscard]] Result<std::wstring> TextAt(HANDLE process, std::span<const std::byte> bytes,
                                          std::size_t offset, ProcessWidth width) {
  const std::optional<std::uint16_t> length = nt::ReadAt<std::uint16_t>(bytes, offset);
  const std::optional<std::uint64_t> buffer = PointerAt(bytes, offset + PointerSize(width), width);
  if (!length || !buffer) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"UNICODE_STRING outside the entry"));
  }
  std::wstring text(*length / sizeof(wchar_t), L'\0');
  if (text.empty()) {
    return text;
  }
  Result<void> read = ReadProcessBytes(process, *buffer, std::as_writable_bytes(std::span(text)));
  if (!read) {
    return std::unexpected(read.error());
  }
  return text;
}

// Decodes one loader entry copied from the process into `bytes`.
[[nodiscard]] Result<LoaderEntry> DecodeEntry(HANDLE process, std::uint64_t address,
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
  Result<std::wstring> full_name = TextAt(process, bytes, offsets.entry_full_name, width);
  if (!full_name) {
    return std::unexpected(full_name.error());
  }
  Result<std::wstring> base_name = TextAt(process, bytes, offsets.entry_base_name, width);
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
    Result<std::uint32_t> load_count =
        ReadProcessUlong(process, entry.ddag_node + offsets.ddag_load_count);
    if (!load_count) {
      return std::unexpected(load_count.error());
    }
    entry.load_count = *load_count;
  }
  return entry;
}

// Decodes the entries of the process's InLoadOrderModuleList in order until `visit` returns true
// or `max_links` entries are decoded.
template <typename Visit>
[[nodiscard]] Result<void> WalkLoaderEntries(HANDLE process, const PebLoaderOffsets& offsets,
                                             ProcessWidth width, std::size_t max_links,
                                             Visit visit) {
  Result<std::uint64_t> peb = PebAddress(process, width);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  Result<std::uint64_t> ldr = ReadProcessPointer(process, *peb + offsets.peb_ldr, width);
  if (!ldr) {
    return std::unexpected(ldr.error());
  }
  const std::uint64_t head = *ldr + offsets.ldr_in_load_order;
  Result<std::uint64_t> link = ReadProcessPointer(process, head, width);
  std::vector<std::byte> bytes(offsets.entry_size);
  for (std::size_t links = 0; link && *link != head && *link != 0 && links < max_links; ++links) {
    Result<void> read = ReadProcessBytes(process, *link, bytes);
    if (!read) {
      return std::unexpected(read.error());
    }
    Result<LoaderEntry> entry = DecodeEntry(process, *link, bytes, offsets, width);
    if (!entry) {
      return std::unexpected(entry.error());
    }
    if (visit(*std::move(entry))) {
      return {};
    }
    link = PointerAt(bytes, 0, width).value_or(0);  // InLoadOrderLinks.Flink
  }
  if (!link) {
    return std::unexpected(link.error());
  }
  return {};
}

}  // namespace

Result<std::vector<LoaderEntry>> ReadFirstLoaderEntries(HANDLE process,
                                                        const PebLoaderOffsets& offsets,
                                                        ProcessWidth width, std::size_t count) {
  std::vector<LoaderEntry> entries;
  Result<void> walked =
      WalkLoaderEntries(process, offsets, width, count, [&entries](LoaderEntry entry) {
        entries.push_back(std::move(entry));
        return false;
      });
  if (!walked) {
    return std::unexpected(walked.error());
  }
  return entries;
}

Result<LoaderEntry> FindLoaderEntry(HANDLE process, const PebLoaderOffsets& offsets,
                                    ProcessWidth width, std::uint64_t dll_base) {
  std::optional<LoaderEntry> found;
  Result<void> walked = WalkLoaderEntries(process, offsets, width, kMaxLoaderLinks,
                                          [&found, dll_base](LoaderEntry entry) {
                                            if (entry.dll_base != dll_base) {
                                              return false;
                                            }
                                            found = std::move(entry);
                                            return true;
                                          });
  if (!walked) {
    return std::unexpected(walked.error());
  }
  if (!found) {
    return std::unexpected(Error::Win32(
        ERROR_NOT_FOUND, std::format(L"no loader entry for the module at 0x{:X}", dll_base)));
  }
  return *std::move(found);
}

Result<std::uint64_t> ReadImageBase(HANDLE process, const PebLoaderOffsets& offsets,
                                    ProcessWidth width) {
  Result<std::uint64_t> peb = PebAddress(process, width);
  if (!peb) {
    return std::unexpected(peb.error());
  }
  return ReadProcessPointer(process, *peb + offsets.peb_image_base, width);
}

Result<ProcessParameters> ReadProcessParameters(HANDLE process,
                                                const ProcessParametersOffsets& offsets,
                                                ProcessWidth width) {
  Result<std::uint64_t> peb = PebAddress(process, width);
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
