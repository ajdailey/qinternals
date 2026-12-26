#include "image_compare.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/native/process_image.h"
#include "qi/workers/process_reads.h"

namespace qi::enrich::detail {
namespace {

constexpr std::uint64_t kChunk = std::uint64_t{1} << 20U;  // Bytes compared at a time.
constexpr std::uint32_t kErrorCancelled = 1223;            // ERROR_CANCELLED
constexpr std::uint64_t kMostRelocationBytes = std::uint64_t{16} << 20U;

[[nodiscard]] Error BadImage(std::wstring what) {
  return Error::Win32(pe::kErrorBadExeFormat, std::move(what));
}

[[nodiscard]] std::wstring NameOf(const pe::Section& section) {
  std::wstring name;
  for (const char c : section.name) {
    if (c == '\0') {
      break;
    }
    name.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  }
  return name;
}

// Sets `bytes`, which start at `start`, to `from` where they overlap [rva, rva + size).
void Mask(std::span<std::byte> bytes, std::span<const std::byte> from, std::uint64_t start,
          std::uint64_t rva, std::uint64_t size) {
  const std::uint64_t begin = std::max(start, rva);
  const std::uint64_t end = std::min(start + bytes.size(), rva + size);
  if (begin < end) {
    const auto offset = static_cast<std::size_t>(begin - start);
    const auto count = static_cast<std::size_t>(end - begin);
    std::ranges::copy(from.subspan(offset, count), bytes.subspan(offset, count).begin());
  }
}

// Adds `delta` to each value `relocations` names in `bytes`, which start at `start`. A value cut by
// either end takes `from`'s bytes: it is not compared.
void Relocate(std::span<std::byte> bytes, std::span<const std::byte> from, std::uint64_t start,
              const std::vector<pe::Relocation>& relocations, std::uint64_t delta) {
  const auto first = std::ranges::lower_bound(
      relocations, start - std::min<std::uint64_t>(start, 8), {}, &pe::Relocation::rva);
  for (auto it = first; it != relocations.end() && it->rva < start + bytes.size(); ++it) {
    const std::uint64_t rva = it->rva;
    // Another type's bytes cannot be predicted: at most 8 of them are left out.
    const std::uint64_t width = it->width == 0 ? sizeof(std::uint64_t) : it->width;
    if (it->width == 0 || rva < start || rva + width > start + bytes.size()) {
      Mask(bytes, from, start, rva, width);
      continue;
    }
    std::byte* value = bytes.subspan(static_cast<std::size_t>(rva - start)).data();
    if (it->width == sizeof(std::uint64_t)) {
      std::uint64_t word = 0;
      std::memcpy(&word, value, sizeof(word));
      word += delta;
      std::memcpy(value, &word, sizeof(word));
    } else {
      std::uint32_t word = 0;
      std::memcpy(&word, value, sizeof(word));
      word += static_cast<std::uint32_t>(delta);
      std::memcpy(value, &word, sizeof(word));
    }
  }
}

// Whether `headers` are of an IL-only PE32 .NET image whose optional header the loader made PE32+:
// the magic in memory reads 0x20B.
[[nodiscard]] Result<bool> LoaderRewroteHeaders(const pe::ImageHeaders& headers,
                                                std::uint64_t file_size, const pe::ReadRange& read,
                                                const ReadImage& memory) {
  constexpr std::uint64_t kMagicBeforeImageBase = 28;  // PE32: ImageBase at 28, Magic at 0.
  constexpr std::uint16_t kPe32PlusMagic = 0x20B;
  constexpr std::uint64_t kComFlags = 16;  // IMAGE_COR20_HEADER.Flags
  constexpr std::uint32_t kIlOnly = 1;     // COMIMAGE_FLAGS_ILONLY
  const std::optional<pe::FileRange> cor = pe::FileRangeOf(headers, headers.com_descriptor);
  if (headers.pe32_plus || !cor || cor->size < kComFlags + sizeof(std::uint32_t) ||
      cor->offset + kComFlags + sizeof(std::uint32_t) > file_size) {
    return false;
  }
  const Result<std::vector<std::byte>> flags =
      read({.offset = cor->offset + kComFlags, .size = sizeof(std::uint32_t)});
  const Result<std::vector<std::byte>> magic =
      memory(static_cast<std::uint32_t>(headers.image_base_field.offset - kMagicBeforeImageBase),
             sizeof(std::uint16_t));
  if (!flags) {
    return std::unexpected(flags.error());
  }
  if (!magic) {
    return std::unexpected(magic.error());
  }
  if (flags->size() != sizeof(std::uint32_t)) {
    return false;
  }
  std::uint32_t value = 0;
  std::memcpy(&value, flags->data(), sizeof(value));
  std::uint16_t loaded = 0;
  std::memcpy(&loaded, magic->data(), sizeof(loaded));
  return (value & kIlOnly) != 0 && loaded == kPe32PlusMagic;
}

// The places the file's function override entries name (pe::FunctionOverrideRelocations), by RVA;
// empty for a file without a dynamic value relocation table.
[[nodiscard]] Result<std::vector<pe::Relocation>> FunctionOverrides(const pe::ImageHeaders& headers,
                                                                    std::uint64_t file_size,
                                                                    const pe::ReadRange& read) {
  constexpr std::uint64_t kMostLoadConfigBytes = 0x1000;
  constexpr std::uint64_t kTableHeader = 8;
  const std::optional<pe::FileRange> range = pe::FileRangeOf(headers, headers.load_config);
  if (!range || range->offset >= file_size) {
    return std::vector<pe::Relocation>{};
  }
  const Result<std::vector<std::byte>> config =
      read({.offset = range->offset,
            .size = std::min({range->size, kMostLoadConfigBytes, file_size - range->offset})});
  if (!config) {
    return std::unexpected(config.error());
  }
  const std::optional<std::uint64_t> table = pe::DynamicRelocationsOffset(headers, *config);
  if (!table) {
    return std::vector<pe::Relocation>{};
  }
  if (*table + kTableHeader > file_size) {
    return std::unexpected(BadImage(L"dynamic value relocation table: past the end of the file"));
  }
  const Result<std::vector<std::byte>> header = read({.offset = *table, .size = kTableHeader});
  if (!header) {
    return std::unexpected(header.error());
  }
  std::uint32_t size = 0;
  if (header->size() == kTableHeader) {
    std::memcpy(&size, std::span(*header).subspan(sizeof(std::uint32_t)).data(), sizeof(size));
  }
  if (size > kMostRelocationBytes || *table + kTableHeader + size > file_size) {
    return std::unexpected(BadImage(L"dynamic value relocation table: past the end of the file"));
  }
  const Result<std::vector<std::byte>> bytes =
      read({.offset = *table, .size = kTableHeader + size});
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  Result<std::vector<pe::Relocation>> overrides =
      pe::FunctionOverrideRelocations(*bytes, headers.pe32_plus);
  if (overrides) {
    std::ranges::sort(*overrides, {}, &pe::Relocation::rva);
  }
  return overrides;
}

// The first offset where `a` and `b` differ; nullopt when they do not.
[[nodiscard]] std::optional<std::size_t> FirstDifferent(std::span<const std::byte> a,
                                                        std::span<const std::byte> b) {
  const auto [left, right] = std::ranges::mismatch(a, b);
  return left == a.end() ? std::nullopt : std::optional(static_cast<std::size_t>(left - a.begin()));
}

}  // namespace

Result<std::optional<ImageDifference>> CompareImage(const pe::ImageHeaders& headers,
                                                    std::uint64_t file_size,
                                                    const pe::ReadRange& read,
                                                    const ReadImage& memory, std::uint64_t base,
                                                    const std::stop_token& stop,
                                                    const CompareOptions& options) {
  struct Part {
    std::wstring name;
    std::uint64_t rva = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
  };
  const Result<bool> rewritten = options.il_only_as_loaded
                                     ? LoaderRewroteHeaders(headers, file_size, read, memory)
                                     : Result<bool>(false);
  if (!rewritten) {
    return std::unexpected(rewritten.error());
  }
  const std::uint64_t delta = base - headers.image_base;
  std::vector<pe::Relocation> relocations;
  std::vector<pe::Relocation> overrides;
  // Each part in chunks: relocated, then the parts the loader writes set to memory's bytes.
  const auto compare = [&](const Part& part) -> Result<std::optional<ImageDifference>> {
    for (std::uint64_t done = 0; done < part.size; done += kChunk) {
      if (stop.stop_requested()) {
        return std::unexpected(Error::Win32(kErrorCancelled, L"image comparison canceled"));
      }
      const std::uint64_t count = std::min(kChunk, part.size - done);
      Result<std::vector<std::byte>> file = read({.offset = part.offset + done, .size = count});
      if (!file) {
        return std::unexpected(file.error());
      }
      if (file->size() != count) {
        return std::unexpected(BadImage(std::format(L"{}: the file ends early", part.name)));
      }
      const std::uint64_t rva = part.rva + done;
      const Result<std::vector<std::byte>> image =
          memory(static_cast<std::uint32_t>(rva), static_cast<std::uint32_t>(count));
      if (!image) {
        if (workers::WasGivenUp(image.error())) {
          return std::unexpected(image.error());
        }
        return ImageDifference{
            .rva = static_cast<std::uint32_t>(rva), .part = part.name, .unreadable = true};
      }
      Relocate(*file, *image, rva, relocations, delta);
      if (part.rva == 0) {
        Mask(*file, *image, rva, headers.image_base_field.offset, headers.image_base_field.size);
      }
      if (!*rewritten) {
        Mask(*file, *image, rva, headers.import_address_table.rva,
             headers.import_address_table.size);
      }
      // A place of another type: at most 8 bytes, as Relocate leaves out.
      constexpr std::uint64_t kWidest = sizeof(std::uint64_t);
      for (auto it = std::ranges::lower_bound(overrides, rva - std::min(rva, kWidest), {},
                                              &pe::Relocation::rva);
           it != overrides.end() && it->rva < rva + count; ++it) {
        Mask(*file, *image, rva, it->rva, it->width == 0 ? kWidest : it->width);
      }
      if (const std::optional<std::size_t> at = FirstDifferent(*file, *image)) {
        return ImageDifference{.rva = static_cast<std::uint32_t>(rva + *at), .part = part.name};
      }
    }
    return std::nullopt;
  };

  if (!*rewritten) {
    const Part header{.name = L"headers",
                      .rva = 0,
                      .offset = 0,
                      .size = std::min<std::uint64_t>(headers.size_of_headers, file_size)};
    Result<std::optional<ImageDifference>> differs = compare(header);
    if (!differs || *differs) {
      return differs;
    }
  }
  if (delta != 0 && !*rewritten && (headers.characteristics & pe::kRelocsStripped) != 0) {
    return ImageDifference{
        .part = std::format(L"loaded at 0x{:X}, and its file has no relocations", base)};
  }
  // The loader applies neither base relocations nor imports to an image whose headers it rewrote
  // (measured on 26100: three IL-only images at a moved base).
  if (const std::optional<pe::FileRange> range = pe::FileRangeOf(headers, headers.base_relocations);
      delta != 0 && range && !*rewritten) {
    if (range->size > kMostRelocationBytes || range->offset + range->size > file_size) {
      return std::unexpected(BadImage(L"base relocations: past the end of the file"));
    }
    const Result<std::vector<std::byte>> block = read(*range);
    if (!block) {
      return std::unexpected(block.error());
    }
    Result<std::vector<pe::Relocation>> parsed = pe::ParseRelocations(*block);
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    relocations = *std::move(parsed);
    std::ranges::sort(relocations, {}, &pe::Relocation::rva);
  }
  if (options.function_overrides_only) {
    Result<std::vector<pe::Relocation>> named = FunctionOverrides(headers, file_size, read);
    if (!named) {
      return std::unexpected(named.error());
    }
    overrides = *std::move(named);
  }
  for (const pe::Section& section : headers.sections) {
    // Windows writes its function override thunks into "fothk" as it maps the image (measured on
    // 26100: cmd.exe, suspended before its first instruction).
    const bool code = (section.characteristics & pe::kSectionExecutable) != 0 &&
                      (section.characteristics & pe::kSectionWritable) == 0 &&
                      (options.function_overrides_only || NameOf(section) != L"fothk");
    const std::uint64_t size = section.virtual_size == 0
                                   ? section.raw_size
                                   : std::min(section.raw_size, section.virtual_size);
    if (!code || size == 0) {
      continue;
    }
    if (std::uint64_t{section.raw_offset} + size > file_size) {
      return std::unexpected(
          BadImage(std::format(L"section {}: past the end of the file", NameOf(section))));
    }
    Result<std::optional<ImageDifference>> differs = compare({.name = NameOf(section),
                                                              .rva = section.virtual_address,
                                                              .offset = section.raw_offset,
                                                              .size = size});
    if (!differs || *differs) {
      return differs;
    }
  }
  return std::nullopt;
}

Error ExitedError(const std::wstring& place) {
  constexpr std::uint32_t kErrorPartialCopy = 299;  // ERROR_PARTIAL_COPY
  return Error::Win32(kErrorPartialCopy, place + L": not read, the process has exited");
}

Result<std::optional<std::wstring>> DescribeDifference(
    const Result<std::optional<ImageDifference>>& found, const ImageMemory& memory) {
  if (!found) {
    return std::unexpected(found.error());
  }
  if (!*found) {
    return std::nullopt;
  }
  const ImageDifference& difference = **found;
  if (!difference.rva) {
    return difference.part;
  }
  std::wstring place = std::format(L"{} at RVA 0x{:X}", difference.part, *difference.rva);
  if (!difference.unreadable) {
    return place;
  }
  constexpr std::uint32_t kErrorPartialCopy = 299;  // ERROR_PARTIAL_COPY
  if (!memory.mapped) {
    return std::unexpected(Error::Win32(kErrorPartialCopy, place + L": not read"));
  }
  if (memory.exited()) {
    return std::unexpected(ExitedError(place));
  }
  // A query fails once the process's address space is gone, which can be after the check above.
  const Result<native::MemoryRegion> region = memory.region(*difference.rva);
  if (!region) {
    return std::unexpected(memory.exited() ? ExitedError(place) : region.error());
  }
  if (!region->image || region->allocation_base != memory.base) {
    return std::unexpected(
        Error::Win32(kErrorMappingUnmapped, place + L": not read, the mapping was unmapped"));
  }
  return std::format(L"{} cannot be read (protection 0x{:X})", place, region->protection);
}

}  // namespace qi::enrich::detail
