#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace qi::capture::fuzz {

// `file` with the hashes that its index and trailer should hold, where both can be found: a changed
// byte then reaches the checks behind the hashes. Any other input comes back as it is.
[[nodiscard]] std::vector<std::byte> Resealed(std::span<const std::byte> file);

// `file`, a good one, with every section stored and `change` applied to the content of one, which
// `pick` selects; sizes, places and hashes fit. Empty for a file that is not good.
[[nodiscard]] std::vector<std::byte> WithChangedSection(
    std::span<const std::byte> file, std::size_t pick,
    const std::function<void(std::span<std::byte> content)>& change);

// Loads the input as it is and resealed, and writes the rows of what loads as CSV.
int QicLoadOneInput(const std::uint8_t* data, std::size_t size);

}  // namespace qi::capture::fuzz
