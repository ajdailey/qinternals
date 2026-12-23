#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <type_traits>

namespace qi::capture {

// `size` elements in one allocation, each unset until it is written: a page takes physical memory
// at its first write only.
template <typename T>
class UnsetBuffer {
  static_assert(std::is_trivially_default_constructible_v<T> && std::is_trivially_copyable_v<T>);

 public:
  explicit UnsetBuffer(std::size_t size)
      : size_(size), first_(std::allocator<T>().allocate(size), Free{.size = size}) {}

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::span<T> all() noexcept { return {first_.get(), size_}; }
  [[nodiscard]] std::span<const T> all() const noexcept { return {first_.get(), size_}; }

 private:
  struct Free {
    std::size_t size = 0;
    void operator()(T* first) const noexcept { std::allocator<T>().deallocate(first, size); }
  };

  std::size_t size_;
  std::unique_ptr<T, Free> first_;
};

}  // namespace qi::capture
