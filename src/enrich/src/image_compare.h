#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "image_relocations.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/file_source.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich::detail {

// Reads `size` bytes of an image in memory at `rva`; fails unless every byte is read.
using ReadImage =
    std::function<Result<std::vector<std::byte>>(std::uint32_t rva, std::uint32_t size)>;

// Where an image in memory first differs from its file.
struct ImageDifference {
  std::optional<std::uint32_t> rva{};  // Nullopt for an image the loader cannot have put there.
  std::wstring part;                   // The section's name, "headers", or why the base cannot be.
  bool unreadable = false;             // The read of memory at `rva` failed.

  friend bool operator==(const ImageDifference&, const ImageDifference&) = default;
};

struct CompareOptions {
  // An IL-only PE32 .NET image that a 64-bit process runs has its optional header rewritten by the
  // loader (enrich README, "Image in memory"): with this on, such an image's headers are not
  // compared, its base relocations not applied and its import address table compared. Off until
  // measured.
  bool il_only_as_loaded = false;
  // Windows writes its function override thunks into "fothk" as it maps an image. Off: "fothk" is
  // left out. On: it is compared like other code, and only the places the file's function override
  // entries name (pe::FunctionOverrideRelocations) are left out, in every section. Off until
  // measured.
  bool function_overrides_only = false;
};

// Compares an image loaded at `base` with its file, `headers` of the file and `read` over its
// `file_size` bytes, in this order. `relocated` is the file's, one for all its images:
// 1. the headers, but ImageBase, which the loader sets; they hold no relocation;
// 2. a file whose relocations were stripped cannot be at another base: a difference;
// 3. every section that is executable and not writable but "fothk" (CompareOptions), with the
//    file's base relocations applied for `base` (none without a relocation directory; the bytes of
//    another type left out), and then without the import address table, which the loader writes.
// An image whose headers the loader rewrote, under CompareOptions::il_only_as_loaded, skips step 1
// and step 2, gets no relocations and keeps its import address table: the loader writes neither.
// The other read-only sections are left out: the loader writes their delay-load tables and
// control-flow-guard pointers. nullopt when nothing differs. A failed read of `memory` is a
// difference (ImageDifference::unreadable) at the RVA of that read, but one that was given up
// (workers::WasGivenUp) fails the comparison. Fails with the error of a read of the file or, under
// CompareOptions::il_only_as_loaded, of the headers in memory, with ERROR_CANCELLED once `stop` is
// requested, looked at before each 1 MiB, and with the errors of `relocated`.
[[nodiscard]] Result<std::optional<ImageDifference>> CompareImage(
    const pe::ImageHeaders& headers, std::uint64_t file_size, const pe::ReadRange& read,
    FileRelocations& relocated, const ReadImage& memory, std::uint64_t base,
    const std::stop_token& stop, const CompareOptions& options = {});

// The error of a read of `place` that failed because the process is ending: ERROR_PARTIAL_COPY,
// "<place>: not read, the process has exited".
[[nodiscard]] Error ExitedError(const std::wstring& place);

// SourceFile::CompareImage's answer for `found`, a comparison of `memory`: "section .text at RVA
// 0x1000", or ".text at RVA 0x1000 cannot be read (protection 0x101)" inside a mapping of the file
// that is still there. Memory that cannot be read fails with ERROR_PARTIAL_COPY at the base the PEB
// names (ImageMemory::mapped false) and once the process has exited (ImageMemory::exited), with
// kErrorMappingUnmapped where the region at the RVA now (ImageMemory::region) is no image mapped at
// the base, and with the query's error when it fails and the process is not ending (asked again
// after the query).
[[nodiscard]] Result<std::optional<std::wstring>> DescribeDifference(
    const Result<std::optional<ImageDifference>>& found, const ImageMemory& memory);

}  // namespace qi::enrich::detail
