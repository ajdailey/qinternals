#include "read_bounds.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <stop_token>
#include <string>
#include <utility>

#include "qi/capture/open_objects.h"

namespace qi::capture::detail {

ReadBounds::ReadBounds(std::stop_token stop)
    : stop_(std::move(stop)), deadline_(std::chrono::steady_clock::now() + kOpenObjectsBound) {}

std::wstring ReadBounds::Reached() const {
  if (stop_.stop_requested()) {
    return L"stopped";
  }
  if (named_ >= kMaxOpenObjects) {
    return std::format(L"cut at {} objects", kMaxOpenObjects);
  }
  if (name_bytes_ >= kMostNameBytes) {
    constexpr std::size_t kMiB = std::size_t{1} << 20U;
    return std::format(L"cut at {} MiB of names", kMostNameBytes / kMiB);
  }
  if (std::chrono::steady_clock::now() >= deadline_) {
    return std::format(L"cut at {} s", kOpenObjectsBound.count());
  }
  return {};
}

void ReadBounds::Named(const std::wstring& name) noexcept {
  ++named_;
  name_bytes_ += name.size() * sizeof(wchar_t);
}

bool ReadBounds::Skips(std::uint32_t pid) const {
  const auto found = given_up_.find(pid);
  return found != given_up_.end() && found->second >= kMostGivenUp;
}

}  // namespace qi::capture::detail
