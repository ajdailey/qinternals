#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qi::capture::detail {

static_assert(std::endian::native == std::endian::little);

// Appends integers in little-endian and texts (docs/qic-format.md, "Conventions").
class ByteWriter {
 public:
  explicit ByteWriter(std::vector<std::byte>& to) : to_(&to) {}

  template <std::integral Number>
  void Put(Number value) {
    const auto bytes = std::bit_cast<std::array<std::byte, sizeof(Number)>>(value);
    to_->insert(to_->end(), bytes.begin(), bytes.end());
  }
  void PutBytes(std::span<const std::byte> bytes) {
    to_->insert(to_->end(), bytes.begin(), bytes.end());
  }
  // `text` has at most 65,535 units.
  void PutText(std::wstring_view text) {
    Put(static_cast<std::uint16_t>(text.size()));
    for (const wchar_t unit : text) {
      Put(static_cast<std::uint16_t>(unit));
    }
  }

 private:
  std::vector<std::byte>* to_;
};

// Reads what ByteWriter wrote. A read past the end gives 0 or no text and makes ok() false for
// good; nothing outside the bytes is read.
class ByteReader {
 public:
  explicit ByteReader(std::span<const std::byte> bytes) : rest_(bytes) {}

  template <std::integral Number>
  [[nodiscard]] Number Take() {
    Number value{};
    const std::span<const std::byte> from = TakeBytes(sizeof(Number));
    if (ok_) {
      std::memcpy(&value, from.data(), sizeof(Number));
    }
    return value;
  }
  // The next `count` bytes, or none.
  [[nodiscard]] std::span<const std::byte> TakeBytes(std::size_t count) {
    if (!ok_ || count > rest_.size()) {
      ok_ = false;
      return {};
    }
    const std::span<const std::byte> taken = rest_.first(count);
    rest_ = rest_.subspan(count);
    return taken;
  }
  // Sets `to` to the next text, of at most `most` units.
  void TakeText(std::size_t most, std::wstring& to) {
    to.clear();
    const std::size_t units = Take<std::uint16_t>();
    if (units > most) {
      ok_ = false;
    }
    ByteReader from(TakeBytes(units * sizeof(std::uint16_t)));
    if (!ok_) {
      return;
    }
    to.reserve(units);
    std::generate_n(std::back_inserter(to), units,
                    [&from] { return static_cast<wchar_t>(from.Take<std::uint16_t>()); });
  }

  [[nodiscard]] bool ok() const noexcept { return ok_; }
  // Whether every byte was read and none past the end.
  [[nodiscard]] bool AtEnd() const noexcept { return ok_ && rest_.empty(); }

 private:
  std::span<const std::byte> rest_;
  bool ok_ = true;
};

}  // namespace qi::capture::detail
