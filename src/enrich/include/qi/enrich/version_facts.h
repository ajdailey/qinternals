#pragma once

#include <cstdint>
#include <string>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich {

// "a.b.c.d" of VS_FIXEDFILEINFO's file version.
[[nodiscard]] std::wstring FileVersionText(const pe::FixedFileInfo& fixed);

// The facts of a version resource. The three strings come from one string table, never from two
// languages: the first that has one of them, by pe::LanguageRank, then in the resource's own order.
// Spaces around a string are left out. The file version is the fixed one; without it, the table's
// FileVersion string.
[[nodiscard]] VersionFacts FactsOf(const pe::VersionInfo& version);

// The facts of the file of `size` bytes that `read` reads: its headers (64 KiB at most), its
// resource directory (1 MiB at most in one read) and its version resource (64 KiB at most), however
// large the file is. Of one version resource per language, pe::LanguageRank chooses the one read.
// Empty facts for a file that is no PE image or has no version resource; fails for a malformed one
// and with the error of `read`.
[[nodiscard]] Result<VersionFacts> ReadVersionFacts(std::uint64_t size, const pe::ReadRange& read);

}  // namespace qi::enrich
