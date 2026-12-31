#pragma once

#include <objbase.h>
#include <wil/resource.h>
#include <windows.h>

namespace qi::ui {

// A COM apartment for one shell call, released with the object: the shell may run an extension that
// needs a single-threaded one.
[[nodiscard]] inline auto ShellApartment() {
  const HRESULT initialized =
      CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  return wil::scope_exit([initialized]() noexcept {
    if (SUCCEEDED(initialized)) {
      CoUninitialize();
    }
  });
}

}  // namespace qi::ui
