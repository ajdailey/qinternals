#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace qi::capture::detail {

// Texts by a small number, copied into blocks. A text for which kMostBlocks have no room clears the
// cache first; one longer than a block, or with a number from kMostTexts up, is not kept. Not
// thread-safe.
class TextCache {
 public:
  static constexpr std::size_t kBlockBytes = std::size_t{1} << 20;
  static constexpr std::size_t kMostBlocks = 32;
  static constexpr std::uint32_t kMostTexts = std::uint32_t{1} << 20;

  // The text of `number`, valid until the next Set or Clear; nullopt when there is none.
  [[nodiscard]] std::optional<std::string_view> Find(std::uint32_t number) const;
  void Set(std::uint32_t number, std::string_view text);
  void Clear() noexcept;

 private:
  struct Ref {
    std::uint32_t at = 0;  // The first byte's place in the blocks plus one; 0: none.
    std::uint32_t size = 0;
  };

  std::vector<Ref> refs_;
  std::vector<std::string> blocks_;  // Each reserved at kBlockBytes, so that none grows.
};

}  // namespace qi::capture::detail
