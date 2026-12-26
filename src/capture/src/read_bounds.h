#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <stop_token>
#include <string>

namespace qi::capture::detail {

// What one read of the open files or keys takes at most, so that a program with many handles, long
// names or handles whose name query does not return leaves the others theirs. One thread uses it.
class ReadBounds {
 public:
  // Of all names: kMaxOpenObjects of 200 characters have some 100 MiB, 100,000 have 40 MiB.
  static constexpr std::size_t kMostNameBytes = std::size_t{256} << 20;
  // The objects of one process whose name query was given up, at 50 ms each a tenth of
  // kOpenObjectsBound. A program with a synchronous pipe read waiting has one or two.
  static constexpr std::size_t kMostGivenUp = 20;

  explicit ReadBounds(std::stop_token stop);

  // Why the read takes no more names; empty while it does.
  [[nodiscard]] std::wstring Reached() const;
  void Named(const std::wstring& name) noexcept;
  // An object, and the process whose handle to it was used.
  struct Query {
    std::uint32_t pid = 0;
    std::uint64_t object = 0;
  };
  // The name query of `query` was given up. False when one of the object was before: the resolver
  // then answers without a query.
  bool GivenUp(const Query& query) {
    const bool queried = objects_.insert(query.object).second;
    given_up_[query.pid] += queried ? 1U : 0U;
    return queried;
  }
  // Whether no more names of `pid` are queried.
  [[nodiscard]] bool Skips(std::uint32_t pid) const;

 private:
  std::stop_token stop_;
  std::chrono::steady_clock::time_point deadline_;
  std::size_t named_ = 0;
  std::size_t name_bytes_ = 0;
  std::set<std::uint64_t> objects_;                // Whose name query was given up,
  std::map<std::uint32_t, std::size_t> given_up_;  // and how many by process.
};

}  // namespace qi::capture::detail
