#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <stop_token>
#include <string>

namespace qi::capture::detail {

// What one read of the open files or keys takes at most, so that a program with many handles, long
// names or handles whose name query does not return leaves the others theirs. One thread uses it.
class ReadBounds {
 public:
  // Of all names: kMaxOpenObjects of 200 characters have some 100 MiB, 100,000 have 40 MiB.
  static constexpr std::size_t kMostNameBytes = std::size_t{256} << 20;
  // The name queries given up for one process, at 50 ms each a tenth of kOpenObjectsBound. A
  // program with a synchronous pipe read waiting has one or two.
  static constexpr std::size_t kMostGivenUp = 20;

  explicit ReadBounds(std::stop_token stop);

  // Why the read takes no more names; empty while it does.
  [[nodiscard]] std::wstring Reached() const;
  void Named(const std::wstring& name) noexcept;
  // A name query of the process `pid` was given up.
  void GivenUp(std::uint32_t pid) { ++given_up_[pid]; }
  // Whether no more names of `pid` are queried.
  [[nodiscard]] bool Skips(std::uint32_t pid) const;

 private:
  std::stop_token stop_;
  std::chrono::steady_clock::time_point deadline_;
  std::size_t named_ = 0;
  std::size_t name_bytes_ = 0;
  std::map<std::uint32_t, std::size_t> given_up_;
};

}  // namespace qi::capture::detail
