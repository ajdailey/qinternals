#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/enrich/symbol_server.h"
#include "qi/native/private_folder.h"
#include "qi/native/run_user.h"

namespace qi::enrich::detail {

// A download in progress, in the cache folder itself: qi-download-<pid>-<n>.partial, a name only
// QInternals writes.
inline constexpr std::wstring_view kPartialPrefix = L"qi-download-";
inline constexpr std::wstring_view kPartialSuffix = L".partial";
// A partial file not written for this long is a leftover: a download writes at least once per
// receive limit (30 s) or ends.
inline constexpr std::chrono::minutes kLeftoverAge{2};

[[nodiscard]] std::wstring PartialName(std::uint32_t pid, std::uint64_t number);
// Whether `name` is one PartialName gives.
[[nodiscard]] bool IsPartialName(std::wstring_view name) noexcept;

// The cache folder as a PrivateFolder: checked, the folders above it too when `chosen`, and created
// owner-only under kIfMissing, for `user`. A folder CheckCacheFolder refuses fails with
// ERROR_BAD_PATHNAME.
[[nodiscard]] Result<native::PrivateFolder> OpenCache(
    const std::wstring& folder, native::PrivateFolder::Create create, bool chosen,
    const native::RunUser& user = native::ProcessRunUser());

// Fails with ERROR_INVALID_DATA unless `file` is an MSF 7.00 PDB that is the one `pdb` asks for
// (pe::IsPdbFor); with the read's error when it cannot be read.
[[nodiscard]] Result<void> CheckPdb(const native::PrivateFile& file, const PdbKey& pdb);

// The PDB `pdb` in the cache, its folders and the file opened by handle, checked and held in
// FetchedPdb::hold with `cache`; nullopt when it is missing. A file that is not the PDB asked for
// is deleted, and nullopt returned.
[[nodiscard]] Result<std::optional<FetchedPdb>> FindCached(
    const std::shared_ptr<const native::PrivateFolder>& cache, const PdbKey& pdb);

// Deletes the partial files of the cache folder not written for kLeftoverAge; returns how many.
std::size_t RemoveLeftovers(const native::PrivateFolder& cache);

// Deletes what the cache layout holds: <name>\<key>\<name> files and the folders they leave empty,
// and the leftover partial files. Any other file, and a junction or link, stays. Checks `stop`
// between files.
[[nodiscard]] Result<CacheCleared> ClearCache(const native::PrivateFolder& cache,
                                              const std::stop_token& stop);

}  // namespace qi::enrich::detail
