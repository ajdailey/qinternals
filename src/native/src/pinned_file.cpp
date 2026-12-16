#include "pinned_file.h"

// bcrypt.h needs windows.h first.
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <utility>
#include <vector>

#include "final_path.h"
#include "qi/native/text.h"

namespace qi::native {
namespace {

constexpr std::size_t kSha256Bytes = 32;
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
  std::array<UCHAR, kSha256Bytes> hash{};
  std::vector<UCHAR> input(bytes.size());
  std::ranges::transform(bytes, input.begin(),
                         [](std::byte value) { return std::to_integer<UCHAR>(value); });
  const NTSTATUS status =
      BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, input.data(),
                 static_cast<ULONG>(input.size()), hash.data(), static_cast<ULONG>(hash.size()));
  if (status < 0) {
    return std::unexpected(Error::NtStatus(status, L"BCryptHash(SHA-256)"));
  }
  std::wstring text;
  for (const UCHAR value : hash) {
    text.append(std::format(L"{:02x}", value));
  }
  return text;
}

PinnedFile::PinnedFile(wil::unique_hfile file) noexcept : file_(std::move(file)) {}

Result<PinnedFile> PinnedFile::Open(const std::wstring& path, std::wstring_view sha256) {
  wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!file) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"CreateFileW({})", path)));
  }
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
