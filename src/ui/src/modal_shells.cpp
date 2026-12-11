#include "qi/ui/modal_shells.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>

namespace qi::ui {

ModalShells::~ModalShells() {
  for (const std::uintptr_t timer : rechecks_) {
    dispatcher_->Cancel(timer);
  }
}

void ModalShells::Opened(HWND modal) {
  if (std::ranges::find(modals_, modal) == modals_.end()) {
    modals_.push_back(modal);
  }
}

void ModalShells::Closed(HWND modal) noexcept { std::erase(modals_, modal); }

HWND ModalShells::Owner(HWND window) const {
  HWND owner = window;
  bool found = true;
  while (found) {
    found = false;
    for (HWND modal : modals_) {
      if (modal != owner && IsWindowVisible(modal) != FALSE && IsIconic(modal) == FALSE &&
          GetWindow(modal, GW_OWNER) == owner) {
        owner = modal;
        found = true;
        break;
      }
    }
  }
  return owner;
}

bool ModalShells::Shown() const {
  return std::ranges::any_of(modals_, [](HWND modal) { return IsWindowVisible(modal) != FALSE; });
}

bool OwnerChain::Contains(HWND owner) const noexcept {
  for (HWND at = window_; at != nullptr; at = GetWindow(at, GW_OWNER)) {
    if (at == owner) {
      return true;
    }
  }
  return false;
}

void ModalShells::WhenClear(workers::DispatchTask task) {
  Await(nullptr, true, std::make_shared<workers::DispatchTask>(std::move(task)));
}

void ModalShells::WhenReachable(HWND window, workers::DispatchTask task) {
  Await(window, false, std::make_shared<workers::DispatchTask>(std::move(task)));
}

bool ModalShells::Blocked(HWND window, bool own_modals) const {
  if (window != nullptr && IsIconic(window) != FALSE) {
    return true;
  }
  return std::ranges::any_of(modals_, [window, own_modals](HWND modal) {
    return IsWindowVisible(modal) != FALSE &&
           (own_modals || window == nullptr || !OwnerChain(modal).Contains(window));
  });
}

void ModalShells::Await(HWND window, bool own_modals, std::shared_ptr<workers::DispatchTask> task) {
  if ((window != nullptr && IsWindow(window) == FALSE) || !Blocked(window, own_modals)) {
    (*task)();
    return;
  }
  auto id = std::make_shared<std::uintptr_t>(0);
  *id = dispatcher_->After(kModalRecheck, L"modal recheck",
                           [this, window, own_modals, id, task = std::move(task)]() mutable {
                             std::erase(rechecks_, *id);
                             Await(window, own_modals, std::move(task));
                           });
  if (*id != 0) {
    rechecks_.push_back(*id);
  }
}

}  // namespace qi::ui
