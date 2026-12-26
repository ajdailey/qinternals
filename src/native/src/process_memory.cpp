#include "process_memory.h"

#include <bit>
#include <cstring>
#include <expected>
#include <format>

namespace qi::native {
namespace {

// UNICODE_STRING.Length: the low 16 bits of the first 32; MaximumLength is the high half.
constexpr std::uint32_t kLengthMask = 0xFFFFU;

}  // namespace

Result<void> ReadProcessBytes(HANDLE process, std::uint64_t address, std::span<std::byte> out,
                              const SystemCalls& calls) {
  SIZE_T read = 0;
  BOOL done = FALSE;
  DWORD error = ERROR_SUCCESS;
  const auto* source = std::bit_cast<const void*>(static_cast<std::uintptr_t>(address));
  if (Result<void> made = calls.Run([&] {
        done = ReadProcessMemory(process, source, out.data(), out.size(), &read);
        error = done == FALSE ? GetLastError() : ERROR_SUCCESS;
      });
      !made) {
    return made;
  }
  if (done == FALSE || read != out.size()) {
    return std::unexpected(
        Error::Win32(error == ERROR_SUCCESS ? ERROR_PARTIAL_COPY : error,
                     std::format(L"ReadProcessMemory(0x{:X}, {} bytes)", address, out.size())));
  }
  return {};
}

Result<std::uint32_t> ReadProcessUlong(HANDLE process, std::uint64_t address) {
  std::uint32_t value = 0;
  Result<void> read =
      ReadProcessBytes(process, address, std::as_writable_bytes(std::span(&value, 1)));
  if (!read) {
    return std::unexpected(read.error());
  }
  return value;
}

Result<std::uint64_t> ReadProcessPointer(HANDLE process, std::uint64_t address,
                                         layouts::ProcessWidth width) {
  if (width == layouts::ProcessWidth::kWow64) {
    return ReadProcessUlong(process, address);
  }
  std::uint64_t value = 0;
  Result<void> read =
      ReadProcessBytes(process, address, std::as_writable_bytes(std::span(&value, 1)));
  if (!read) {
    return std::unexpected(read.error());
  }
  return value;
}

Result<std::wstring> ReadProcessUnicodeString(HANDLE process, std::uint64_t address,
                                              layouts::ProcessWidth width,
                                              std::uint64_t buffer_base) {
  Result<std::uint32_t> lengths = ReadProcessUlong(process, address);
  if (!lengths) {
    return std::unexpected(lengths.error());
  }
  Result<std::uint64_t> buffer =
      ReadProcessPointer(process, address + layouts::PointerSize(width), width);
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  const std::uint32_t length_bytes = *lengths & kLengthMask;
  std::wstring text(length_bytes / sizeof(wchar_t), L'\0');
  if (text.empty()) {
    return text;
  }
  const std::uint64_t text_address = *buffer == 0 ? 0 : *buffer + buffer_base;
  Result<void> read = ReadProcessBytes(process, text_address,
                                       std::as_writable_bytes(std::span(text.data(), text.size())));
  if (!read) {
    return std::unexpected(read.error());
  }
  return text;
}

}  // namespace qi::native
