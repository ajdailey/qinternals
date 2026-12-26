#include "qi/native/sha256.h"

#include <windows.h>

// bcrypt.h needs windows.h first.
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <limits>
#include <span>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::native {

Result<Sha256Digest> DigestOf(std::span<const std::byte> bytes) {
  if (bytes.size() > std::numeric_limits<ULONG>::max()) {
    return std::unexpected(Error::Win32(ERROR_FILE_TOO_LARGE, L"BCryptHash(SHA-256)"));
  }
  // BCryptHash takes its input as writable memory.
  std::vector<UCHAR> input(bytes.size());
  std::ranges::transform(bytes, input.begin(),
                         [](std::byte value) { return std::to_integer<UCHAR>(value); });
  std::array<UCHAR, kSha256Bytes> hash{};
  const NTSTATUS status =
      BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, input.data(),
                 static_cast<ULONG>(input.size()), hash.data(), static_cast<ULONG>(hash.size()));
  if (status < 0) {
    return std::unexpected(Error::NtStatus(status, L"BCryptHash(SHA-256)"));
  }
  Sha256Digest digest{};
  std::ranges::transform(hash, digest.begin(), [](UCHAR value) { return std::byte{value}; });
  return digest;
}

}  // namespace qi::native
