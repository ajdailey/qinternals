#pragma once

#include <windows.h>

#include <array>
#include <optional>

#include "qi/snapshot/highlight.h"

namespace qi::ui {

class ModalShells;

// Asks the user for a color. UI thread only; the tests answer in its place.
class ColorChooser {
 public:
  ColorChooser() = default;
  ColorChooser(const ColorChooser&) = delete;
  ColorChooser& operator=(const ColorChooser&) = delete;
  ColorChooser(ColorChooser&&) = delete;
  ColorChooser& operator=(ColorChooser&&) = delete;
  virtual ~ColorChooser() = default;

  // Modal over `owner`, starting at `initial`; nullopt when canceled. Runs a message loop of its
  // own, so it is not called inside a UiTask, and anything can have closed when it returns.
  [[nodiscard]] virtual std::optional<snapshot::Rgb> Choose(HWND owner, snapshot::Rgb initial,
                                                            ModalShells& modals) = 0;
};

// Windows' color dialog (ChooseColorW), registered with the modals while it shows.
class Win32ColorChooser final : public ColorChooser {
 public:
  [[nodiscard]] std::optional<snapshot::Rgb> Choose(HWND owner, snapshot::Rgb initial,
                                                    ModalShells& modals) override;

 private:
  static constexpr std::size_t kCustomColors = 16;  // What ChooseColorW takes.
  std::array<COLORREF, kCustomColors> custom_{};    // Kept for the next call.
};

}  // namespace qi::ui
