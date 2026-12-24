#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <span>

#include "qi/common/expected.h"

namespace qi::native {

// XPRESS with Huffman coding through the Compression API's buffer mode, whose output carries its
// own uncompressed size. Each object owns one API handle and is used by one thread at a time.
class Compressor {
 public:
  [[nodiscard]] static Result<Compressor> Create();

  Compressor(Compressor&& other) noexcept;
  Compressor& operator=(Compressor&& other) noexcept;
  Compressor(const Compressor&) = delete;
  Compressor& operator=(const Compressor&) = delete;
  ~Compressor();

  // Compresses `bytes`, which are not empty, into `to`. The size written; nullopt when it does not
  // fit, and `to` then has no meaning.
  [[nodiscard]] Result<std::optional<std::size_t>> Compress(std::span<const std::byte> bytes,
                                                            std::span<std::byte> to) const;

 private:
  struct State;
  explicit Compressor(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

class Decompressor {
 public:
  [[nodiscard]] static Result<Decompressor> Create();

  Decompressor(Decompressor&& other) noexcept;
  Decompressor& operator=(Decompressor&& other) noexcept;
  Decompressor(const Decompressor&) = delete;
  Decompressor& operator=(const Decompressor&) = delete;
  ~Decompressor();

  // Decompresses `bytes`, which can be anything, into the whole of `to`. Never writes past `to`.
  // ERROR_BAD_COMPRESSION_BUFFER when the content is damaged or has another size than `to`; damage
  // can also give other bytes without an error, so a caller compares a hash first.
  [[nodiscard]] Result<void> Decompress(std::span<const std::byte> bytes,
                                        std::span<std::byte> to) const;

 private:
  struct State;
  explicit Decompressor(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
