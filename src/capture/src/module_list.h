#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "qi/capture/event.h"

namespace qi::capture::detail {

struct ModuleUnload {
  std::uint64_t id = 0;  // A number no list was given before.
  std::uint64_t base = 0;
};

// The images mapped in one address space, by base. A load that overlaps earlier images replaces
// them: their unload was not seen.
class ModuleList {
 public:
  // `id` is a number no list was given before: the image's, and the list's version from then on.
  // Returns how many entries the list grew by, below 0 when it replaced more than one.
  std::ptrdiff_t Load(std::uint64_t id, std::uint64_t base, std::uint64_t size, std::wstring path);
  // Whether an image overlaps `size` bytes at `base`.
  [[nodiscard]] bool Overlaps(std::uint64_t base, std::uint64_t size) const;
  // Whether an image of `size` bytes is at `base`.
  [[nodiscard]] bool Has(std::uint64_t base, std::uint64_t size) const;
  // Whether an image was there; if so, the list has a new version.
  bool Unload(const ModuleUnload& unload);
  // The image that holds `address`, or null.
  [[nodiscard]] const ModuleInfo* Find(std::uint64_t address) const;
  [[nodiscard]] std::span<const std::unique_ptr<const ModuleInfo>> modules() const noexcept {
    return modules_;
  }
  [[nodiscard]] std::size_t size() const noexcept { return modules_.size(); }
  // Changes with the list, and no two lists with a module have the same; 0 before the first load.
  [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
  // The paths' bytes.
  [[nodiscard]] std::size_t text_bytes() const noexcept { return text_bytes_; }

 private:
  std::vector<std::unique_ptr<const ModuleInfo>> modules_;  // By base; none overlap.
  std::size_t text_bytes_ = 0;
  std::uint64_t version_ = 0;
};

}  // namespace qi::capture::detail
