#pragma once

#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>

namespace qi::capture::detail {

// A vector whose first items are dropped in constant time on average, however many are behind them:
// their places are given back once they are half of all. Not thread-safe.
template <typename T>
class FrontList {
 public:
  using Iterator = std::vector<T>::iterator;
  using ConstIterator = std::vector<T>::const_iterator;

  FrontList() = default;
  explicit FrontList(std::size_t count) : items_(count) {}

  [[nodiscard]] Iterator begin() noexcept { return items_.begin() + Offset(); }
  [[nodiscard]] Iterator end() noexcept { return items_.end(); }
  [[nodiscard]] ConstIterator begin() const noexcept { return items_.begin() + Offset(); }
  [[nodiscard]] ConstIterator end() const noexcept { return items_.end(); }
  [[nodiscard]] std::size_t size() const noexcept { return items_.size() - dropped_; }
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }
  [[nodiscard]] T& front() { return items_.at(dropped_); }
  [[nodiscard]] const T& front() const { return items_.at(dropped_); }

  [[nodiscard]] T& At(std::size_t index) { return items_.at(dropped_ + index); }
  [[nodiscard]] const T& At(std::size_t index) const { return items_.at(dropped_ + index); }

  // The items held, dropped ones whose places were not given back included.
  [[nodiscard]] std::size_t Places() const noexcept { return items_.size(); }

  void Insert(const Iterator& before, T item) { items_.insert(before, std::move(item)); }
  // Drops the items before `first`.
  void DropBefore(const Iterator& first) {
    for (auto item = begin(); item != first; ++item) {
      *item = T{};
      ++dropped_;
    }
    if (dropped_ != 0 && 2 * dropped_ >= items_.size()) {
      items_.erase(items_.begin(), begin());
      dropped_ = 0;
    }
  }
  void DropFront() { DropBefore(std::next(begin())); }

 private:
  [[nodiscard]] std::ptrdiff_t Offset() const noexcept {
    return static_cast<std::ptrdiff_t>(dropped_);
  }

  std::vector<T> items_;
  std::size_t dropped_ = 0;
};

}  // namespace qi::capture::detail
