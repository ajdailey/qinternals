#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "qi/common/expected.h"
#include "qi/pe/pe_image.h"

namespace qi::pe {

inline constexpr std::uint32_t kErrorNotFound = 1168;  // ERROR_NOT_FOUND

// A PDB's GUID as stored: Data1, Data2 and Data3 little-endian, then the 8 bytes of Data4.
inline constexpr std::size_t kPdbGuidSize = 16;
using PdbGuid = std::array<std::byte, kPdbGuidSize>;

// The PDB an image's CodeView debug record (RSDS) names.
struct PdbReference {
  PdbGuid guid{};
  std::uint32_t age = 0;
  // The last component of the recorded path, after the last '\' or '/', as stored (UTF-8 by
  // convention, not checked). Never empty.
  std::string name;

  friend bool operator==(const PdbReference&, const PdbReference&) = default;
};

// The debug directory holds at most this many entries read; a CodeView record at most this many
// bytes.
inline constexpr std::size_t kMaxDebugEntries = 64;
inline constexpr std::uint32_t kMaxCodeViewRecord = 0x10000;

// The first RSDS CodeView record of the debug directory, read through `read`: the directory alone,
// then the record, each inside `file_size`. Fails with kErrorNotFound when the image has no debug
// directory or no RSDS record in it; kErrorBadExeFormat when the directory lies outside a section's
// file data, or the record outside the file, over kMaxCodeViewRecord bytes, or with no NUL or an
// empty name; or with the error of `read`.
[[nodiscard]] Result<PdbReference> ReadPdbReference(const ImageHeaders& headers,
                                                    std::uint64_t file_size, const ReadRange& read);

// What a PDB file says it is: the PDB info stream's GUID and age, and the DBI stream's age when the
// file has a DBI stream with a header.
struct PdbIdentity {
  PdbGuid guid{};
  std::uint32_t age = 0;
  std::optional<std::uint32_t> dbi_age;

  friend bool operator==(const PdbIdentity&, const PdbIdentity&) = default;
};

// Limits of ReadPdbIdentity: the stream directory's bytes and its number of streams.
inline constexpr std::uint32_t kMaxPdbDirectoryBytes = 64U << 20U;
inline constexpr std::uint32_t kMaxPdbStreams = 1U << 20U;

// The identity of the MSF 7.00 file of `file_size` bytes that `read` reads: the superblock, the
// block map, the start of the stream directory, and the first bytes of streams 1 and 3, never the
// whole file. Fails with kErrorInvalidData for another format, a block size other than a power of
// two from 512 to 65536, a block index past the file, a directory over the limits, or an info
// stream shorter than its header; or with the error of `read`.
[[nodiscard]] Result<PdbIdentity> ReadPdbIdentity(std::uint64_t file_size, const ReadRange& read);

// Whether the PDB is the one `reference` asks for: the same GUID, and the age of its info stream or
// of its DBI stream equal to the reference's.
[[nodiscard]] bool IsPdbFor(const PdbIdentity& pdb, const PdbReference& reference) noexcept;

}  // namespace qi::pe
