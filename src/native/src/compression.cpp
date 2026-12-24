#include "qi/native/compression.h"

#include <wil/resource.h>
#include <windows.h>

// compressapi.h needs windows.h first.
#include <compressapi.h>

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::native {

struct Compressor::State {
  wil::unique_any<COMPRESSOR_HANDLE, decltype(&::CloseCompressor), ::CloseCompressor> handle;
};

struct Decompressor::State {
  wil::unique_any<DECOMPRESSOR_HANDLE, decltype(&::CloseDecompressor), ::CloseDecompressor> handle;
};

Result<Compressor> Compressor::Create() {
  auto state = std::make_unique<State>();
  if (CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, state->handle.put()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"CreateCompressor(XPRESS_HUFF)"));
  }
  return Compressor(std::move(state));
}

Compressor::Compressor(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
Compressor::Compressor(Compressor&& other) noexcept = default;
Compressor& Compressor::operator=(Compressor&& other) noexcept = default;
Compressor::~Compressor() = default;

Result<std::optional<std::size_t>> Compressor::Compress(std::span<const std::byte> bytes,
                                                        std::span<std::byte> to) const {
  SIZE_T written = 0;
  if (::Compress(state_->handle.get(), bytes.data(), bytes.size(), to.data(), to.size(),
                 &written) != FALSE) {
    return std::optional<std::size_t>(written);
  }
  const DWORD error = GetLastError();
  if (error == ERROR_INSUFFICIENT_BUFFER) {
    return std::optional<std::size_t>();
  }
  return std::unexpected(Error::Win32(error, L"Compress"));
}

Result<Decompressor> Decompressor::Create() {
  auto state = std::make_unique<State>();
  if (CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, state->handle.put()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"CreateDecompressor(XPRESS_HUFF)"));
  }
  return Decompressor(std::move(state));
}

Decompressor::Decompressor(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
Decompressor::Decompressor(Decompressor&& other) noexcept = default;
Decompressor& Decompressor::operator=(Decompressor&& other) noexcept = default;
Decompressor::~Decompressor() = default;

Result<void> Decompressor::Decompress(std::span<const std::byte> bytes,
                                      std::span<std::byte> to) const {
  SIZE_T written = 0;
  if (::Decompress(state_->handle.get(), bytes.data(), bytes.size(), to.data(), to.size(),
                   &written) == FALSE) {
    const DWORD error = GetLastError();
    // The size in the content is above that of `to`, or `bytes` is empty.
    return std::unexpected(Error::Win32(
        error == ERROR_INSUFFICIENT_BUFFER ? ERROR_BAD_COMPRESSION_BUFFER : error, L"Decompress"));
  }
  if (written != to.size()) {
    return std::unexpected(Error::Win32(ERROR_BAD_COMPRESSION_BUFFER, L"Decompress: another size"));
  }
  return {};
}

}  // namespace qi::native
