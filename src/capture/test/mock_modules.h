// A ModuleSource with one module, for the store's tests.

#pragma once

#include <cstdint>

#include "qi/capture/event.h"

namespace qi::capture::test {

// `module`, in user space or the kernel's; its id is the version. It must outlive this.
class OneModule final : public ModuleSource {
 public:
  explicit OneModule(const ModuleInfo& module) noexcept : module_(&module) {}

  [[nodiscard]] ModuleVersions Versions() const override {
    return {.user = module_->id, .kernel = module_->id};
  }
  [[nodiscard]] const ModuleInfo* ModuleAt(std::uint64_t address) const override {
    return address - module_->base < module_->size ? module_ : nullptr;
  }

 private:
  const ModuleInfo* module_;
};

}  // namespace qi::capture::test
