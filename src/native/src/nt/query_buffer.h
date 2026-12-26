#pragma once

#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "nt/ntdll.h"
#include "qi/common/expected.h"

namespace qi::native::nt {

// A T copied from `bytes` at `offset`; nullopt when it does not fit. The copy needs no
// alignment in `bytes`.
template <typename T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] std::optional<T> ReadAt(std::span<const std::byte> bytes,
                                      std::size_t offset) noexcept {
  if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) {
    return std::nullopt;
  }
  T value{};
  std::memcpy(&value, bytes.subspan(offset).data(), sizeof(T));
  return value;
}

// `length_bytes` of UTF-16 at `offset` in `bytes`; nullopt when they do not fit or the length
// is odd.
[[nodiscard]] std::optional<std::wstring> ReadText(std::span<const std::byte> bytes,
                                                   std::size_t offset, std::size_t length_bytes);

// The text of a UNICODE_STRING a query wrote into `bytes`, whose Buffer points into `bytes`;
// nullopt when Buffer or Length falls outside.
[[nodiscard]] std::optional<std::wstring> StringInBuffer(std::span<const std::byte> bytes,
                                                         const UNICODE_STRING& text);

// The {status, needed} pair a QueryGrowing query returns.
struct QueryStatus {
  NTSTATUS status;
  std::size_t needed;
};

// The largest buffer QueryGrowing allocates unless its caller sets another limit.
inline constexpr std::size_t kMaxQueryBuffer = std::size_t{64} << 20U;

// Runs query(data, size), which returns a QueryStatus, with a buffer that starts at `initial` bytes
// (at least 1) and grows on STATUS_INFO_LENGTH_MISMATCH, STATUS_BUFFER_OVERFLOW and
// STATUS_BUFFER_TOO_SMALL, up to `most`: to `needed` plus an eighth, or as much of it as
// fits, when the call reports a larger size, since a system-wide table can grow before the next
// call, or else double.
// Returns the buffer the successful call filled, or the last status as an Error naming
// `operation`.
template <typename Query>
[[nodiscard]] Result<std::vector<std::byte>> QueryGrowing(std::size_t initial,
                                                          const wchar_t* operation, Query query,
                                                          std::size_t most = kMaxQueryBuffer) {
  std::vector<std::byte> buffer(std::max<std::size_t>(initial, 1));
  for (;;) {
    const auto [status, needed] = query(buffer.data(), buffer.size());
    if (status >= 0) {  // Success; STATUS_BUFFER_OVERFLOW is a warning, which is negative.
      return buffer;
    }
    const bool grow = status == kStatusInfoLengthMismatch || status == kStatusBufferOverflow ||
                      status == kStatusBufferTooSmall;
    const std::size_t next = needed > buffer.size()
                                 ? std::max(needed, std::min(needed + (needed / 8), most))
                                 : buffer.size() * 2;
    if (!grow || next > most) {
      return std::unexpected(Error::NtStatus(status, operation));
    }
    buffer.assign(next, std::byte{0});
  }
}

}  // namespace qi::native::nt
