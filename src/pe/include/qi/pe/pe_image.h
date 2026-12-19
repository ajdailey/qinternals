#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"

namespace qi::pe {

// Parsers over the bytes of a PE file as stored on disk (sections at their file offsets, not
// mapped). No I/O: the caller reads or maps the file. Every offset, count and length is checked
// against the span; a malformed image fails with an Error naming the structure and its offset,
// never a read outside the span.

inline constexpr std::uint32_t kErrorBadExeFormat = 193;           // ERROR_BAD_EXE_FORMAT
inline constexpr std::uint32_t kErrorInvalidData = 13;             // ERROR_INVALID_DATA
inline constexpr std::uint32_t kErrorResourceTypeNotFound = 1813;  // ERROR_RESOURCE_TYPE_NOT_FOUND

inline constexpr std::uint16_t kDllCharacteristicsDynamicBase = 0x0040;
// The section table holds at most this many entries (PE format).
inline constexpr std::size_t kMaxSections = 96;

struct DataDirectory {
  std::uint32_t rva = 0;
  std::uint32_t size = 0;
};

// Bytes of a file.
struct FileRange {
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
};

inline constexpr std::size_t kSectionNameBytes = 8;

struct Section {
  std::array<char, kSectionNameBytes> name{};  // Not NUL-terminated when all 8 bytes are used.
  std::uint32_t virtual_address = 0;
  std::uint32_t virtual_size = 0;
  std::uint32_t raw_offset = 0;
  std::uint32_t raw_size = 0;
  std::uint32_t characteristics = 0;  // IMAGE_SCN_*
};

struct ImageHeaders {
  std::uint16_t machine = 0;  // IMAGE_FILE_MACHINE_*: 0x8664 x64, 0xAA64 ARM64, 0x14C x86.
  bool pe32_plus = false;     // Optional header magic 0x20B; 0x10B is PE32.
  std::uint64_t image_base = 0;
  std::uint32_t entry_point = 0;  // RVA; 0 for an image without one.
  std::uint32_t size_of_image = 0;
  std::uint32_t time_date_stamp = 0;
  std::uint16_t characteristics = 0;
  std::uint16_t dll_characteristics = 0;
  std::uint32_t size_of_headers = 0;
  // Where the file holds ImageBase, which the loader can set to the base it chose, and its width.
  FileRange image_base_field;
  DataDirectory export_directory;
  DataDirectory resource_directory;
  DataDirectory debug_directory;  // Empty when the header ends before it.
  DataDirectory base_relocations;
  DataDirectory import_address_table;  // Written by the loader.
  DataDirectory com_descriptor;        // The .NET (COR20) header.
  DataDirectory load_config;           // IMAGE_LOAD_CONFIG_DIRECTORY.
  // The embedded signatures, as the header states it: it can lie past the end of the file. Empty
  // for an image without one.
  FileRange certificate_table;
  std::vector<Section> sections;

  [[nodiscard]] bool dynamic_base() const noexcept {
    return (dll_characteristics & kDllCharacteristicsDynamicBase) != 0;
  }
};

inline constexpr std::uint16_t kRelocsStripped = 0x0001;         // IMAGE_FILE_RELOCS_STRIPPED
inline constexpr std::uint32_t kSectionExecutable = 0x20000000;  // IMAGE_SCN_MEM_EXECUTE
inline constexpr std::uint32_t kSectionWritable = 0x80000000;    // IMAGE_SCN_MEM_WRITE

// The DOS, file and optional headers and the section table. Fails with kErrorBadExeFormat.
[[nodiscard]] Result<ImageHeaders> ParseHeaders(std::span<const std::byte> image);

// Where the file holds `directory`'s bytes: nullopt when it has none, or they are not all in one
// section's file data.
[[nodiscard]] std::optional<FileRange> FileRangeOf(const ImageHeaders& headers,
                                                   DataDirectory directory) noexcept;

// A base relocation: the RVA of a value the loader adds the difference of the bases to, and the
// value's width in bytes: 4 for HIGHLOW, 8 for DIR64, 0 for any other type, whose bytes a reader
// cannot predict.
struct Relocation {
  std::uint32_t rva = 0;
  std::uint8_t width = 0;

  friend bool operator==(const Relocation&, const Relocation&) = default;
};
// The relocations of the base relocation directory's bytes, in order, ABSOLUTE padding left out.
// Fails with kErrorBadExeFormat for a block shorter than its header or running past `directory`.
[[nodiscard]] Result<std::vector<Relocation>> ParseRelocations(
    std::span<const std::byte> directory);

// The file offset of the dynamic value relocation table that `load_config`, the bytes at
// FileRangeOf(headers.load_config), names by section and offset; nullopt when the load
// configuration has no such fields, names none, or names a place outside that section's file data.
[[nodiscard]] std::optional<std::uint64_t> DynamicRelocationsOffset(
    const ImageHeaders& headers, std::span<const std::byte> load_config) noexcept;
// The places that the function override entries (IMAGE_DYNAMIC_RELOCATION_FUNCTION_OVERRIDE) of
// a version 1 dynamic value relocation table name, in table order: `table` starts at its
// IMAGE_DYNAMIC_RELOCATION_TABLE header. The width is 4 for X64_REL32 and ARM64_BRANCH26, 0 for
// any other type. Fails with kErrorBadExeFormat for another version, or an entry, an override or a
// relocation block running past its container.
[[nodiscard]] Result<std::vector<Relocation>> FunctionOverrideRelocations(
    std::span<const std::byte> table, bool pe32_plus);

// The names in the export table, in table order; empty when the image has no export directory.
// Fails with kErrorBadExeFormat when the directory, the name table or a name lies outside a
// section's file data, a name has no NUL within kMaxExportName bytes, the table has more than
// kMaxExportNames names (ordinals are 16 bits), or the names copied pass the file's size (name
// RVAs repeating one long name).
inline constexpr std::size_t kMaxExportName = 4096;
inline constexpr std::uint32_t kMaxExportNames = 65536;
[[nodiscard]] Result<std::vector<std::string>> ExportNames(std::span<const std::byte> image,
                                                           const ImageHeaders& headers);

// Where the file holds the export data directory's bytes; nullopt when the image has none, or the
// directory lies outside its section's file data. Linkers put the export directory, its tables and
// its names inside it (the loader tells a forwarder by that range), so a caller can read these
// bytes alone instead of the whole file.
[[nodiscard]] std::optional<FileRange> ExportFileRange(const ImageHeaders& headers) noexcept;
// ExportNames over `block`, the bytes at ExportFileRange. Also fails with kErrorBadExeFormat for a
// table or a name outside the block.
[[nodiscard]] Result<std::vector<std::string>> ExportNamesInBlock(std::span<const std::byte> block,
                                                                  const ImageHeaders& headers);

// The order in which the languages of a version are preferred, lowest first: US English, another
// English, no language, any other. It chooses among version resources (FindVersionRange) and among
// the string tables of one.
[[nodiscard]] int LanguageRank(std::uint16_t language) noexcept;

// The file bytes of the RT_VERSION resource under the first name, in the language LanguageRank
// puts first; the first of equals. Fails with kErrorResourceTypeNotFound when the image has none,
// kErrorBadExeFormat when the resource directory is malformed.
[[nodiscard]] Result<std::span<const std::byte>> FindVersionResource(
    std::span<const std::byte> image, const ImageHeaders& headers);

// Reads `range` of a file: fewer bytes when the file ends first.
using ReadRange = std::function<Result<std::vector<std::byte>>(FileRange range)>;
// Where the file holds that resource, found by reading the resource directory alone, with at most
// 1 MiB in one read, however large the file is. Every range asked of `read` lies inside
// `file_size`. Fails as FindVersionResource, or with the error of `read`.
[[nodiscard]] Result<FileRange> FindVersionRange(const ImageHeaders& headers,
                                                 std::uint64_t file_size, const ReadRange& read);
// The bytes at FindVersionRange, at most kMaxVersionResource: the length field of a version
// resource has 16 bits.
inline constexpr std::uint64_t kMaxVersionResource = 0x10000;
[[nodiscard]] Result<std::vector<std::byte>> ReadVersionResource(const ImageHeaders& headers,
                                                                 std::uint64_t file_size,
                                                                 const ReadRange& read);

// VS_FIXEDFILEINFO.
struct FixedFileInfo {
  std::uint64_t file_version = 0;  // MS << 32 | LS: major.minor.build.revision, 16 bits each.
  std::uint64_t product_version = 0;
  std::uint32_t file_flags_mask = 0;
  std::uint32_t file_flags = 0;
  std::uint32_t file_os = 0;
  std::uint32_t file_type = 0;
  std::uint32_t file_subtype = 0;
  std::uint64_t file_date = 0;

  friend bool operator==(const FixedFileInfo&, const FixedFileInfo&) = default;
};

struct VersionString {
  std::wstring key;    // "CompanyName", "FileDescription", ...
  std::wstring value;  // Up to its first NUL.

  friend bool operator==(const VersionString&, const VersionString&) = default;
};

// One StringTable of StringFileInfo: its key "LLLLCCCC" in hex, language then code page.
struct VersionStringTable {
  std::uint16_t language = 0;
  std::uint16_t code_page = 0;
  std::vector<VersionString> strings;

  friend bool operator==(const VersionStringTable&, const VersionStringTable&) = default;
};

struct VersionInfo {
  std::optional<FixedFileInfo> fixed;      // nullopt when the root carries none.
  std::vector<VersionStringTable> tables;  // Every language, in resource order.

  friend bool operator==(const VersionInfo&, const VersionInfo&) = default;
};

// Parses a VS_VERSIONINFO resource. A block whose length runs past its parent, a key with no
// NUL, a zero-length child or a root key other than VS_VERSION_INFO fails with
// kErrorInvalidData. A String value's length is taken in characters as written, cut at the
// block's end and at the first NUL, since files write it in bytes or characters, with or without
// the NUL. A StringTable whose key is not 8 hex digits, and blocks other than StringFileInfo, are
// skipped.
[[nodiscard]] Result<VersionInfo> ParseVersionResource(std::span<const std::byte> resource);

}  // namespace qi::pe
