#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "qi/snapshot/highlight.h"
#include "qi/ui/color_chooser.h"
#include "qi/ui/dialog.h"

namespace qi::ui {

// View > Highlight Colors, modal: each category with a check box and a sample in its color, which
// the row keeps while selected or under the pointer. Change Color asks the chooser for the selected
// category's color in the theme the window draws; the other theme's colors stay. OK hands the
// palette on.
class HighlightColorsDialog final : public Dialog {
 public:
  struct Callbacks {
    std::function<void(const snapshot::HighlightPalette&)> apply;
    std::function<void()> closed;  // OnClosed rules apply.
  };
  // `chooser` outlives the dialog.
  HighlightColorsDialog(const DialogContext& context, const snapshot::HighlightPalette& palette,
                        ColorChooser& chooser, Callbacks callbacks)
      : Dialog(context), palette_(palette), chooser_(&chooser), callbacks_(std::move(callbacks)) {}

  [[nodiscard]] HWND list() const noexcept { return list_; }
  [[nodiscard]] const snapshot::HighlightPalette& palette() const noexcept { return palette_; }

  // The ids of its list and of Change Color.
  static constexpr int kListId = 410;
  static constexpr int kChangeId = 411;

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  LRESULT OnNotify(LPARAM lparam) override;
  void OnThemeChanged() override;
  void OnClosed() override;
  // Draws the sample cell of `row` in place of the list.
  [[nodiscard]] LRESULT DrawSample(HDC dc, int row) const;
  // Runs the chooser's own message loop.
  void ChangeColor();

  snapshot::HighlightPalette palette_;
  ColorChooser* chooser_;
  Callbacks callbacks_;
  std::wstring sample_;
  HWND list_ = nullptr;
  HWND change_ = nullptr;
  HWND ok_ = nullptr;
  HWND cancel_ = nullptr;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the dialog.
};

}  // namespace qi::ui
