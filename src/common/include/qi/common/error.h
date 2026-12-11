#pragma once

#include <cstdint>
#include <string>

namespace qi {

// The Windows error space an Error's code belongs to.
enum class ErrorKind : std::uint8_t {
  kWin32,     // GetLastError and Win32 API return codes.
  kNtStatus,  // NTSTATUS from NT interfaces.
  kHResult,   // HRESULT from COM and Windows Runtime interfaces.
};

// A failure the caller is expected to handle: a Windows error code, its kind, and the operation
// that returned it (for example L"OpenProcess(4242)"). Returned through qi::Result.
class Error {
 public:
  [[nodiscard]] static Error Win32(std::uint32_t code, std::wstring operation);
  // Takes the signed NTSTATUS value; code() returns the same 32 bits unsigned.
  [[nodiscard]] static Error NtStatus(std::int32_t status, std::wstring operation);
  // Takes the signed HRESULT value; code() returns the same 32 bits unsigned.
  [[nodiscard]] static Error HResult(std::int32_t hresult, std::wstring operation);

  [[nodiscard]] ErrorKind kind() const noexcept { return kind_; }
  [[nodiscard]] std::uint32_t code() const noexcept { return code_; }
  [[nodiscard]] const std::wstring& operation() const noexcept { return operation_; }

  // One line for logs and messages: "<operation>: Win32 error 5 (0x00000005)",
  // "<operation>: NTSTATUS 0xC0000022" or "<operation>: HRESULT 0x80070005".
  [[nodiscard]] std::wstring ToString() const;

  friend bool operator==(const Error&, const Error&) = default;

 private:
  Error(ErrorKind kind, std::uint32_t code, std::wstring operation) noexcept;

  ErrorKind kind_;
  std::uint32_t code_;
  std::wstring operation_;
};

}  // namespace qi
