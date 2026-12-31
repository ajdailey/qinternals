#include "pinned_file.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <utility>
#include <vector>

#include "bounded_open.h"
#include "final_path.h"
#include "nt/ntdll.h"
#include "qi/native/sha256.h"
#include "qi/native/text.h"

namespace qi::native {
namespace {

// Far above the largest symbol DLL; a larger file is not one of them.
constexpr std::int64_t kMaxBytes = 64LL * 1024 * 1024;

[[nodiscard]] Result<std::vector<std::byte>> ReadWhole(HANDLE file, const std::wstring& path) {
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"GetFileSizeEx({})", path)));
  }
  if (size.QuadPart > kMaxBytes) {
    return std::unexpected(Error::Win32(ERROR_FILE_TOO_LARGE, path));
  }
  std::vector<std::byte> bytes(static_cast<std::size_t>(size.QuadPart));
  DWORD read = 0;
  if (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"ReadFile({})", path)));
  }
  if (read != bytes.size()) {
    return std::unexpected(Error::Win32(ERROR_HANDLE_EOF, std::format(L"ReadFile({})", path)));
  }
  return bytes;
}

}  // namespace

Result<std::wstring> Sha256(std::span<const std::byte> bytes) {
  const Result<Sha256Digest> digest = DigestOf(bytes);
  if (!digest) {
    return std::unexpected(digest.error());
  }
  std::wstring text;
  for (const std::byte value : *digest) {
    text.append(std::format(L"{:02x}", std::to_integer<unsigned>(value)));
  }
  return text;
}

PinnedFile::PinnedFile(wil::unique_hfile file) noexcept : file_(std::move(file)) {}

Result<PinnedFile> PinnedFile::Open(const std::wstring& path, std::wstring_view sha256) {
  Result<wil::unique_hfile> opened =
      detail::OpenByPath(path, {.access = FILE_GENERIC_READ,
                                .share = FILE_SHARE_READ,
                                .options = nt::kFileNonDirectoryFile});
  if (!opened) {
    return std::unexpected(opened.error());
  }
  wil::unique_hfile file = *std::move(opened);
  // Links are followed, so the file's provider (OneDrive, deduplication) supplies the bytes; a link
  // is then told by the final path.
  const Result<std::wstring> final_path = FinalPathOf(file.get(), path);
  if (!final_path) {
    return std::unexpected(final_path.error());
  }
  if (!EqualsIgnoringCase(*final_path, path)) {
    return std::unexpected(Error::Win32(ERROR_REPARSE_POINT_ENCOUNTERED,
                                        std::format(L"{}: a link to {}", path, *final_path)));
  }
  const Result<std::vector<std::byte>> bytes = ReadWhole(file.get(), path);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  const Result<std::wstring> actual = Sha256(*bytes);
  if (!actual) {
    return std::unexpected(actual.error());
  }
  if (*actual != sha256) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_IMAGE_HASH,
                     std::format(L"{}: SHA-256 {}, expected {}", path, *actual, sha256)));
  }
  return PinnedFile(std::move(file));
}

}  // namespace qi::native
