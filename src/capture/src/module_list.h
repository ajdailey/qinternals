#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "qi/capture/event.h"

namespace qi::capture::detail {

// The images mapped in one address space, by base. A load that overlaps earlier images replaces
// them: their unload was not seen.
class ModuleList {
 public:
  // Returns how many entries the list grew by, below 0 when it replaced more than one.
  std::ptrdiff_t Load(std::uint64_t id, std::uint64_t base, std::uint64_t size, std::wstring path);
  // Whether an image overlaps `size` bytes at `base`.
  [[nodiscard]] bool Overlaps(std::uint64_t base, std::uint64_t size) const;
  // Whether an image of `size` bytes is at `base`.
  [[nodiscard]] bool Has(std::uint64_t base, std::uint64_t size) const;
  // Whether an image was there.
  bool Unload(std::uint64_t base);
  // The image that holds `address`, or null.
  [[nodiscard]] const ModuleInfo* Find(std::uint64_t address) const;
  [[nodiscard]] std::span<const std::unique_ptr<const ModuleInfo>> modules() const noexcept {
    return modules_;
  }
  [[nodiscard]] std::size_t size() const noexcept { return modules_.size(); }
  // The paths' bytes.
  [[nodiscard]] std::size_t text_bytes() const noexcept { return text_bytes_; }

 private:
  std::vector<std::unique_ptr<const ModuleInfo>> modules_;  // By base; none overlap.
  std::size_t text_bytes_ = 0;
};

}  // namespace qi::capture::detail
