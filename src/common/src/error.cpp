#include "qi/common/error.h"

#include <bit>
#include <format>
#include <utility>

namespace qi {

Error::Error(ErrorKind kind, std::uint32_t code, std::wstring operation) noexcept
    : kind_(kind), code_(code), operation_(std::move(operation)) {}

Error Error::Win32(std::uint32_t code, std::wstring operation) {
  return {ErrorKind::kWin32, code, std::move(operation)};
}

Error Error::NtStatus(std::int32_t status, std::wstring operation) {
  return {ErrorKind::kNtStatus, std::bit_cast<std::uint32_t>(status), std::move(operation)};
}

Error Error::HResult(std::int32_t hresult, std::wstring operation) {
  return {ErrorKind::kHResult, std::bit_cast<std::uint32_t>(hresult), std::move(operation)};
}

std::wstring Error::ToString() const {
  switch (kind_) {
    case ErrorKind::kWin32:
      return std::format(L"{}: Win32 error {} (0x{:08X})", operation_, code_, code_);
    case ErrorKind::kNtStatus:
      return std::format(L"{}: NTSTATUS 0x{:08X}", operation_, code_);
    case ErrorKind::kHResult:
      return std::format(L"{}: HRESULT 0x{:08X}", operation_, code_);
  }
  // Reached only by a kind value outside the enumerators; /we4062 makes an unhandled
  // enumerator a compile error.
  return std::format(L"{}: error 0x{:08X}", operation_, code_);
}

}  // namespace qi
