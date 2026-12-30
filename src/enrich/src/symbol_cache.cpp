#include "symbol_cache.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/enrich/symbol_server.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/native/private_folder.h"
#include "qi/native/run_user.h"
#include "qi/pe/debug_info.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich::detail {
namespace {

constexpr std::uint32_t kErrorFileNotFound = 2;   // ERROR_FILE_NOT_FOUND
constexpr std::uint32_t kErrorCancelled = 1223;   // ERROR_CANCELLED
constexpr std::uint32_t kErrorInvalidData = 13;   // ERROR_INVALID_DATA
constexpr std::uint32_t kErrorBadPathname = 161;  // ERROR_BAD_PATHNAME
constexpr std::size_t kMinKeyText = 33;           // 32 GUID digits and one of the age.
constexpr std::size_t kMaxKeyText = 40;           // An age of 8 digits.

[[nodiscard]] bool IsKeyText(std::wstring_view text) noexcept {
  return text.size() >= kMinKeyText && text.size() <= kMaxKeyText &&
         std::ranges::all_of(
             text, [](wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'); });
}

[[nodiscard]] bool IsDigits(std::wstring_view text) noexcept {
  return !text.empty() &&
         std::ranges::all_of(text, [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}

[[nodiscard]] bool IsLeftover(const native::DirectoryEntry& entry) {
  return !entry.directory && IsPartialName(entry.name) &&
         entry.last_write < std::chrono::file_clock::now() - kLeftoverAge;
}

// A missing file or folder; any other failure is an error.
[[nodiscard]] bool IsMissing(const Error& error) noexcept {
  return error.kind() == ErrorKind::kWin32 && error.code() == kErrorFileNotFound;
}

// Deletes the PDB of the <name>\<key> folders of `cache`, and the folders left empty. Each level is
// held as it is read, and a file is deleted through its folder's handle.
void ClearName(const native::HeldDirectory& cache, std::wstring_view name, CacheCleared& cleared) {
  {
    const Result<native::HeldDirectory> held =
        native::HeldDirectory::OpenIn(cache, name, native::IfMissing::kFail);
    if (!held) {
      return;  // A junction or link, or gone.
    }
    const Result<std::vector<native::DirectoryEntry>> keys = native::ListDirectory(*held);
    if (!keys) {
      return;
    }
    for (const native::DirectoryEntry& key : *keys) {
      if (!key.directory || !IsKeyText(key.name)) {
        continue;
      }
      {
        const Result<native::HeldDirectory> key_folder =
            native::HeldDirectory::OpenIn(*held, key.name, native::IfMissing::kFail);
        if (!key_folder) {
          continue;
        }
        if (native::QueryPathKind(key_folder->Child(name)) == native::PathKind::kFile) {
          ++(native::RemoveFile(*key_folder, name) ? cleared.removed : cleared.kept);
        }
      }
      // A folder that still holds a file, or that another program has open, stays.
      [[maybe_unused]] const Result<void> removed = native::RemoveEmptyFolder(*held, key.name);
    }
  }
  [[maybe_unused]] const Result<void> removed = native::RemoveEmptyFolder(cache, name);
}

// The entries of `cache` and a handle of its own to it: threads that share `cache` can list it at
// the same time.
struct ListedCache {
  native::HeldDirectory folder;
  std::vector<native::DirectoryEntry> entries;
};

[[nodiscard]] Result<ListedCache> ListCache(const native::PrivateFolder& cache) {
  Result<native::HeldDirectory> folder =
      native::HeldDirectory::Open(cache.path(), native::FinalPath::kMustMatch);
  if (!folder) {
    return std::unexpected(folder.error());
  }
  Result<std::vector<native::DirectoryEntry>> entries = native::ListDirectory(*folder);
  if (!entries) {
    return std::unexpected(entries.error());
  }
  return ListedCache{.folder = *std::move(folder), .entries = *std::move(entries)};
}

}  // namespace

// What FetchedPdb::hold keeps open.
struct CacheHold {
  std::shared_ptr<const native::PrivateFolder> cache;
  native::PrivateFolder name;
  native::PrivateFolder key;
  native::PrivateFile file;
};

std::wstring PartialName(std::uint32_t pid, std::uint64_t number) {
  return std::format(L"{}{}-{}{}", kPartialPrefix, pid, number, kPartialSuffix);
}

bool IsPartialName(std::wstring_view name) noexcept {
  if (!name.starts_with(kPartialPrefix) || !name.ends_with(kPartialSuffix)) {
    return false;
  }
  const std::wstring_view middle = name.substr(
      kPartialPrefix.size(), name.size() - kPartialPrefix.size() - kPartialSuffix.size());
  const std::size_t dash = middle.find(L'-');
  return dash != std::wstring_view::npos && IsDigits(middle.substr(0, dash)) &&
         IsDigits(middle.substr(dash + 1));
}

Result<native::PrivateFolder> OpenCache(const std::wstring& folder,
                                        native::PrivateFolder::Create create, bool chosen,
                                        const native::RunUser& user) {
  std::wstring path = folder;
  while (path.size() > 3 && path.ends_with(L'\\')) {
    path.pop_back();
  }
  if (CheckCacheFolder(path)) {
    return std::unexpected(Error::Win32(
        kErrorBadPathname,
        std::format(L"symbol cache {}: not a full path on a drive, or holds ';'", path)));
  }
  return native::PrivateFolder::Open(path, create,
                                     chosen ? native::PrivateFolder::Ancestors::kChecked
                                            : native::PrivateFolder::Ancestors::kTrusted,
                                     user);
}

Result<void> CheckPdb(const native::PrivateFile& file, const PdbKey& pdb) {
  const Result<std::uint64_t> size = file.Size();
  if (!size) {
    return std::unexpected(size.error());
  }
  const pe::ReadRange read = [&file](pe::FileRange range) {
    return file.Read({.offset = range.offset, .count = range.size});
  };
  const Result<pe::PdbIdentity> identity = pe::ReadPdbIdentity(*size, read);
  if (!identity) {
    if (identity.error().code() != kErrorInvalidData) {
      return std::unexpected(identity.error());
    }
    return std::unexpected(Error::Win32(
        kErrorInvalidData, std::format(L"{}: {}", pdb.name, identity.error().operation())));
  }
  if (!pe::IsPdbFor(*identity, pdb.reference)) {
    pe::PdbReference found = pdb.reference;
    found.guid = identity->guid;
    found.age = identity->age;
    return std::unexpected(Error::Win32(
        kErrorInvalidData,
        std::format(L"{}: the file is {}, not {}", pdb.name, KeyText(found), pdb.key)));
  }
  return {};
}

Result<std::optional<FetchedPdb>> FindCached(
    const std::shared_ptr<const native::PrivateFolder>& cache, const PdbKey& pdb) {
  using Found = std::optional<FetchedPdb>;
  Result<native::PrivateFolder> name = cache->Child(pdb.name, native::PrivateFolder::Create::kNo);
  if (!name) {
    return IsMissing(name.error()) ? Result<Found>(Found()) : std::unexpected(name.error());
  }
  Result<native::PrivateFolder> key = name->Child(pdb.key, native::PrivateFolder::Create::kNo);
  if (!key) {
    return IsMissing(key.error()) ? Result<Found>(Found()) : std::unexpected(key.error());
  }
  {
    Result<native::PrivateFile> file = key->ExistingFile(pdb.name);
    if (!file) {
      return IsMissing(file.error()) ? Result<Found>(Found()) : std::unexpected(file.error());
    }
    const Result<void> checked = CheckPdb(*file, pdb);
    if (checked) {
      const std::uint64_t size = file->Size().value_or(0);
      std::wstring folder = key->path();
      auto hold = std::make_shared<const CacheHold>(CacheHold{.cache = cache,
                                                              .name = *std::move(name),
                                                              .key = *std::move(key),
                                                              .file = *std::move(file)});
      return Found(FetchedPdb{
          .folder = std::move(folder), .size = size, .downloaded = false, .hold = std::move(hold)});
    }
    if (checked.error().code() != kErrorInvalidData) {
      return std::unexpected(checked.error());
    }
  }
  // Another PDB under this key, as a store another program filled can hold: deleted, once the
  // check's handle, which shares no delete, has closed.
  if (const Result<void> removed = key->RemoveFile(pdb.name); !removed) {
    return std::unexpected(removed.error());
  }
  return Found();
}

std::size_t RemoveLeftovers(const native::PrivateFolder& cache) {
  const Result<ListedCache> listed = ListCache(cache);
  if (!listed) {
    return 0;
  }
  std::size_t removed = 0;
  for (const native::DirectoryEntry& entry : listed->entries) {
    if (IsLeftover(entry) && cache.RemoveFile(entry.name)) {
      ++removed;
    }
  }
  return removed;
}

Result<CacheCleared> ClearCache(const native::PrivateFolder& cache, const std::stop_token& stop) {
  const Result<ListedCache> listed = ListCache(cache);
  if (!listed) {
    return std::unexpected(listed.error());
  }
  CacheCleared cleared;
  for (const native::DirectoryEntry& entry : listed->entries) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"clear symbol cache canceled"));
    }
    if (IsLeftover(entry)) {
      ++(cache.RemoveFile(entry.name) ? cleared.removed : cleared.kept);
    } else if (entry.directory && IsPlainFileName(entry.name)) {
      ClearName(listed->folder, entry.name, cleared);
    }
  }
  return cleared;
}

}  // namespace qi::enrich::detail
