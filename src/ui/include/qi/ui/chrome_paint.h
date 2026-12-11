#pragma once

#include <windows.h>

#include "qi/ui/theme.h"

namespace qi::ui {

// Each function below installs a comctl32 subclass that paints under Dark (`chrome` set) or
// removes it (null). `chrome` outlives the setting. An exception out of a subclass procedure is
// logged at ERROR through `chrome->dispatcher` and the message goes to the next procedure.

// Paints `window`'s menu bar and the line under it, then redraws the bar. The bar keeps its
// HMENU, so keys, mnemonics and screen readers are unchanged.
void SetMenuBarColors(HWND window, const Chrome* chrome);

// Paints a tab control's strip in place of the control's own drawing.
void SetTabStripColors(HWND tabs, const Chrome* chrome);

// Repaints the text of `window`'s disabled push buttons in `palette->disabled` after the theme
// draws them. `window` is the buttons' parent; only buttons MarkPushButton marked are repainted.
void SetDisabledButtonText(HWND window, const Chrome* chrome);

// Marks `button` for SetDisabledButtonText when it is a push button showing text (its class and
// style read once, here), or clears the mark.
void MarkPushButton(HWND button, const Chrome* chrome);

// Paints a WS_EX_CLIENTEDGE edit's border in `palette->line` over the theme's
// near-white one.
void SetEditBorder(HWND edit, const Chrome* chrome);

// Paints the square where a control's two scroll bars meet in `palette->window`: the theme leaves
// it the light system color.
void SetScrollCorner(HWND control, const Chrome* chrome);

// The list view header's text color, set in the header's custom draw, which its list receives.
void SetHeaderTextColor(HWND list, const Chrome* chrome);

}  // namespace qi::ui
