#pragma once

#include <functional>
#include <memory>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::native::testing {

// Called for each DLL this process loads, by its base name, once it is mapped and before its entry
// point runs. Runs on the loading thread under the loader lock: it must load nothing and wait for
// nothing.
using LoadSeen = std::function<void(std::wstring_view name)>;

// Reports loads to a LoadSeen while it lives (LdrRegisterDllNotification).
class LoadObserver {
 public:
  // Fails where ntdll lacks the notification exports, or with their NTSTATUS.
  [[nodiscard]] static Result<LoadObserver> Watch(LoadSeen seen);

  LoadObserver(LoadObserver&& other) noexcept;
  LoadObserver& operator=(LoadObserver&&) = delete;
  LoadObserver(const LoadObserver&) = delete;
  LoadObserver& operator=(const LoadObserver&) = delete;
  ~LoadObserver();

 private:
  struct State;
  explicit LoadObserver(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native::testing
