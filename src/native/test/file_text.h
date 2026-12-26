#pragma once

// A file's bytes as text, for the tests of the file calls.

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/test_support/result_value.h"

namespace qi::native {

[[nodiscard]] inline std::span<const std::byte> Bytes(std::string_view text) {
  return std::as_bytes(std::span(text.data(), text.size()));
}

[[nodiscard]] inline std::string Text(const std::vector<std::byte>& bytes) {
  std::string text(bytes.size(), '\0');
  std::ranges::transform(bytes, text.begin(), [](std::byte b) { return static_cast<char>(b); });
  return text;
}

// The text `read` holds; a failed read is a test failure with its error, and an empty text.
[[nodiscard]] inline std::string TextOf(Result<std::vector<std::byte>> read) {
  return Text(test_support::ValueOf(std::move(read)).value_or(std::vector<std::byte>{}));
}

}  // namespace qi::native
