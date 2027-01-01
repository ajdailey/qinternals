#include "folded_text.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string_view>
#include <utility>

namespace qi::query::detail {

FoldedText::FoldedText(std::wstring_view text, std::shared_ptr<const CaseTable> fold)
    : fold_(std::move(fold)), folded_(text), shorter_(text.size(), 0) {
  for (wchar_t& unit : folded_) {
    unit = fold_->at(static_cast<std::size_t>(unit));
  }
  std::size_t matched = 0;
  for (std::size_t at = 1; at < folded_.size(); ++at) {
    while (matched > 0 && folded_.at(matched) != folded_.at(at)) {
      matched = shorter_.at(matched - 1);
    }
    if (folded_.at(matched) == folded_.at(at)) {
      ++matched;
    }
    shorter_.at(at) = matched;
  }
}

bool FoldedText::Is(std::wstring_view text) const {
  return text.size() == folded_.size() && Begins(text);
}

bool FoldedText::Begins(std::wstring_view text) const {
  return text.size() >= folded_.size() &&
         std::ranges::equal(text.substr(0, folded_.size()), folded_, {}, [this](wchar_t unit) {
           return fold_->at(static_cast<std::size_t>(unit));
         });
}

bool FoldedText::Ends(std::wstring_view text) const {
  return text.size() >= folded_.size() && Begins(text.substr(text.size() - folded_.size()));
}

bool FoldedText::IsIn(std::wstring_view text) const {
  std::size_t compared = 0;
  return IsIn(text, compared);
}

bool FoldedText::IsIn(std::wstring_view text, std::size_t& compared) const {
  if (folded_.empty()) {
    return true;
  }
  const CaseTable& fold = *fold_;
  std::size_t matched = 0;
  for (const wchar_t unit : text) {
    const wchar_t folded = fold.at(static_cast<std::size_t>(unit));
    ++compared;
    while (matched > 0 && folded_.at(matched) != folded) {
      matched = shorter_.at(matched - 1);
      ++compared;
    }
    if (folded_.at(matched) == folded) {
      ++matched;
    }
    if (matched == folded_.size()) {
      return true;
    }
  }
  return false;
}

}  // namespace qi::query::detail
