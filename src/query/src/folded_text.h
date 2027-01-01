#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "qi/query/regex.h"

namespace qi::query::detail {

// A text compared without case with others, each read in place. Every comparison takes time linear
// in the other text's length, whatever the two texts are.
class FoldedText {
 public:
  FoldedText(std::wstring_view text, std::shared_ptr<const CaseTable> fold);

  [[nodiscard]] bool Is(std::wstring_view text) const;
  [[nodiscard]] bool Begins(std::wstring_view text) const;
  [[nodiscard]] bool Ends(std::wstring_view text) const;
  [[nodiscard]] bool IsIn(std::wstring_view text) const;
  // IsIn, adding to `compared` each comparison of two code units: at most twice the length of
  // `text`.
  [[nodiscard]] bool IsIn(std::wstring_view text, std::size_t& compared) const;

 private:
  std::shared_ptr<const CaseTable> fold_;
  std::wstring folded_;
  // For each length of a match so far, less one: the longest shorter match that ends there too
  // (Knuth-Morris-Pratt).
  std::vector<std::size_t> shorter_;
};

}  // namespace qi::query::detail
