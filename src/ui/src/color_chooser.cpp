#include "qi/ui/color_chooser.h"

#include <windows.h>
// commdlg.h needs windows.h first.
#include <commdlg.h>

#include <bit>
#include <optional>

#include "qi/ui/modal_shells.h"
#include "qi/ui/row_colors.h"

namespace qi::ui {
namespace {

constexpr const wchar_t* kModalsProperty = L"QInternalsModals";

// Registers the dialog from its creation to its destruction; every message goes on to it.
// No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser stops at
// CALLBACK in some definitions.
UINT_PTR Register(HWND dialog, UINT message, WPARAM /*wparam*/, LPARAM lparam) {
  if (message == WM_INITDIALOG) {
    const auto* choice = std::bit_cast<const CHOOSECOLORW*>(lparam);
    auto* modals = std::bit_cast<ModalShells*>(choice->lCustData);
    try {
      modals->Opened(dialog);
      static_cast<void>(SetPropW(dialog, kModalsProperty, modals));
    } catch (...) {
      return 0;  // Out of memory: the dialog still works, unregistered.
    }
  } else if (message == WM_DESTROY) {
    if (const HANDLE modals = RemovePropW(dialog, kModalsProperty)) {
      static_cast<ModalShells*>(modals)->Closed(dialog);
    }
  }
  return 0;
}

}  // namespace

std::optional<snapshot::Rgb> Win32ColorChooser::Choose(HWND owner, snapshot::Rgb initial,
                                                       ModalShells& modals) {
  CHOOSECOLORW choice{};
  choice.lStructSize = sizeof(CHOOSECOLORW);
  choice.hwndOwner = owner;
  choice.rgbResult = ToColorRef(initial);
  choice.lpCustColors = custom_.data();
  choice.Flags = CC_RGBINIT | CC_FULLOPEN | CC_ANYCOLOR | CC_ENABLEHOOK;
  choice.lCustData = std::bit_cast<LPARAM>(&modals);
  choice.lpfnHook = &Register;
  return ChooseColorW(&choice) != FALSE ? std::optional(ToRgb(choice.rgbResult)) : std::nullopt;
}

}  // namespace qi::ui
