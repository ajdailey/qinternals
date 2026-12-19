#include "qi/ui/theme.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <dwmapi.h>
#include <uxtheme.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "qi/snapshot/highlight.h"
#include "qi/ui/chrome_paint.h"
#include "qi/ui/row_colors.h"
#include "qi/ui_native/dark_mode.h"

namespace qi::ui {
namespace {

constexpr COLORREF kDarkWindow = RGB(0x20, 0x20, 0x20);
constexpr COLORREF kDarkField = RGB(0x2b, 0x2b, 0x2b);
constexpr COLORREF kDarkText = RGB(0xe6, 0xe6, 0xe6);
constexpr COLORREF kDarkDim = RGB(0xa0, 0xa0, 0xa0);
constexpr COLORREF kDarkDisabled = RGB(0x80, 0x80, 0x80);
constexpr COLORREF kDarkLine = RGB(0x55, 0x55, 0x55);
constexpr COLORREF kDarkHot = RGB(0x35, 0x35, 0x35);
constexpr COLORREF kDarkSelected = RGB(0x40, 0x40, 0x40);
// Each gives its theme's text a contrast of at least 4.5.
constexpr COLORREF kDarkHeat = RGB(0x8a, 0x3a, 0x1e);
constexpr COLORREF kLightHeat = RGB(0xff, 0x9a, 0x5c);
// A changed row of the Network tab: amber, apart from the new and exiting fills.
constexpr COLORREF kDarkChanged = RGB(0x6e, 0x55, 0x12);
constexpr COLORREF kLightChanged = RGB(0xff, 0xe0, 0x8a);
constexpr std::size_t kClassNameLength = 64;

enum class ControlTheme : std::uint8_t { kDefault, kExplorer, kFields };

// A window's class name, compared without case. Allocates nothing: Apply reads it inside the
// Enum*Windows callbacks.
class ClassName {
 public:
  explicit ClassName(HWND window) noexcept
      : length_(std::max(GetClassNameW(window, name_.data(), static_cast<int>(name_.size())), 0)) {}

  [[nodiscard]] bool Is(std::wstring_view name) const noexcept {
    return CompareStringOrdinal(name_.data(), length_, name.data(), static_cast<int>(name.size()),
                                TRUE) == CSTR_EQUAL;
  }

 private:
  std::array<wchar_t, kClassNameLength> name_{};
  int length_;
};

[[nodiscard]] bool HasStyle(HWND window, LONG_PTR style) noexcept {
  return (GetWindowLongPtrW(window, GWL_STYLE) & style) != 0;
}

// The Highlight Colors default of `category` in the ink of `dark`.
[[nodiscard]] COLORREF MarkFill(snapshot::HighlightCategory category, bool dark) {
  return ToColorRef(snapshot::HighlightPalette::DefaultColor(category, dark));
}

void RedrawFrame(HWND window) noexcept {
  static_cast<void>(
      SetWindowPos(window, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED));
}

}  // namespace

Palette PaletteFor(bool dark) {
  if (dark) {
    return {.dark = true,
            .window = kDarkWindow,
            .field = kDarkField,
            .text = kDarkText,
            .dim = kDarkDim,
            .disabled = kDarkDisabled,
            .line = kDarkLine,
            .hot = kDarkHot,
            .selected = kDarkSelected,
            .heat = kDarkHeat,
            .added = MarkFill(snapshot::HighlightCategory::kNew, true),
            .changed = kDarkChanged,
            .closed = MarkFill(snapshot::HighlightCategory::kExiting, true)};
  }
  return {.dark = false,
          .window = GetSysColor(COLOR_BTNFACE),
          .field = GetSysColor(COLOR_WINDOW),
          .text = GetSysColor(COLOR_WINDOWTEXT),
          .dim = GetSysColor(COLOR_GRAYTEXT),
          .disabled = GetSysColor(COLOR_GRAYTEXT),
          .line = GetSysColor(COLOR_3DSHADOW),
          .hot = GetSysColor(COLOR_HIGHLIGHT),
          .selected = GetSysColor(COLOR_WINDOW),
          .heat = kLightHeat,
          .added = MarkFill(snapshot::HighlightCategory::kNew, false),
          .changed = kLightChanged,
          .closed = MarkFill(snapshot::HighlightCategory::kExiting, false)};
}

Theme::Theme(ui_native::DarkMode& dark_mode, Win32Dispatcher& dispatcher)
    : dark_mode_(&dark_mode), chrome_{.palette = &palette_, .dispatcher = &dispatcher} {
  Set(false);
}

void Theme::Set(bool dark) {
  palette_ = PaletteFor(dark);
  window_brush_.reset(CreateSolidBrush(palette_.window));
  field_brush_.reset(CreateSolidBrush(palette_.field));
  dark_mode_->SetMenuSide(dark);
}

void Theme::Apply(HWND top) {
  SetMenuBarColors(top, chrome());
  SetDisabledButtonText(top, chrome());
  const BOOL immersive = palette_.dark ? TRUE : FALSE;
  static_cast<void>(
      DwmSetWindowAttribute(top, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive)));
  RedrawFrame(top);
  ApplyChildren(top);
  // Tooltips are top-level windows owned by the window whose tools they show.
  static_cast<void>(EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND window, LPARAM self) -> BOOL {
        auto* theme = std::bit_cast<Theme*>(self);
        if (ClassName(window).Is(L"tooltips_class32")) {
          theme->ApplyTooltip(window);
        }
        return TRUE;
      },
      std::bit_cast<LPARAM>(this)));
  static_cast<void>(RedrawWindow(top, nullptr, nullptr,
                                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN));
}

void Theme::ApplyChildren(HWND parent) {
  static_cast<void>(EnumChildWindows(
      parent,
      [](HWND child, LPARAM self) -> BOOL {
        std::bit_cast<Theme*>(self)->ApplyControl(child);
        return TRUE;
      },
      std::bit_cast<LPARAM>(this)));
}

void Theme::ApplyTooltip(HWND tooltip) {
  dark_mode_->AllowForWindow(tooltip, palette_.dark);
  static_cast<void>(
      SetWindowTheme(tooltip, palette_.dark ? L"DarkMode_Explorer" : nullptr, nullptr));
}

void Theme::ApplyControl(HWND control) {
  const ClassName name(control);
  ControlTheme theme = ControlTheme::kDefault;
  if (name.Is(L"button")) {
    theme = ControlTheme::kExplorer;
    MarkPushButton(control, chrome());
    // Apply covers the top-level window's own buttons; these sit in a page or the banner.
    if (const HWND parent = GetParent(control); parent != GetAncestor(control, GA_ROOT)) {
      SetDisabledButtonText(parent, chrome());
    }
  } else if (name.Is(L"listbox")) {
    theme = ControlTheme::kExplorer;
  } else if (name.Is(L"edit")) {
    // A multi-line edit scrolls, and DarkMode_CFD has no dark scroll bar. DarkMode_Explorer
    // draws its border near white.
    const bool multiline = HasStyle(control, ES_MULTILINE);
    theme = multiline ? ControlTheme::kExplorer : ControlTheme::kFields;
    // Only a WS_EX_CLIENTEDGE frame is repainted: a WS_BORDER edit's border stays
    // COLOR_WINDOWFRAME under Dark.
    if ((GetWindowLongPtrW(control, GWL_EXSTYLE) & WS_EX_CLIENTEDGE) != 0) {
      SetEditBorder(control, chrome());
    }
  } else if (name.Is(L"combobox")) {
    theme = ControlTheme::kFields;
  } else if (name.Is(L"syslistview32")) {
    theme = ControlTheme::kExplorer;
    const HWND header = ListView_GetHeader(control);
    if (header != nullptr) {
      dark_mode_->AllowForWindow(header, palette_.dark);
      static_cast<void>(
          SetWindowTheme(header, palette_.dark ? L"DarkMode_ItemsView" : nullptr, nullptr));
    }
    ListView_SetBkColor(control, palette_.field);
    ListView_SetTextBkColor(control, palette_.field);
    ListView_SetTextColor(control, palette_.text);
    SetHeaderTextColor(control, chrome());
    SetScrollCorner(control, chrome());
    // A top-level window: Apply's tooltip pass misses a list made after it.
    if (const HWND tip = ListView_GetToolTips(control); tip != nullptr) {
      ApplyTooltip(tip);
    }
  } else if (name.Is(L"systabcontrol32")) {
    SetTabStripColors(control, chrome());
    return;
  } else {
    return;  // Statics, links and the toolbar draw from their parent's colors.
  }
  const wchar_t* theme_name = nullptr;
  if (palette_.dark) {
    switch (theme) {
      case ControlTheme::kExplorer:
        theme_name = L"DarkMode_Explorer";
        break;
      case ControlTheme::kFields:
        theme_name = L"DarkMode_CFD";
        break;
      case ControlTheme::kDefault:
        break;
    }
  }
  dark_mode_->AllowForWindow(control, palette_.dark);
  static_cast<void>(SetWindowTheme(control, theme_name, nullptr));
  if (HasStyle(control, WS_VSCROLL | WS_HSCROLL)) {
    RedrawFrame(control);
  }
}

std::optional<LRESULT> Theme::ControlColor(UINT message, HDC dc, HWND control) const {
  const bool field =
      message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX ||
      (message == WM_CTLCOLORSTATIC && ClassName(control).Is(L"edit"));  // A read-only edit.
  if (!palette_.dark && field) {
    return std::nullopt;
  }
  const bool enabled = IsWindowEnabled(control) != FALSE;
  static_cast<void>(SetTextColor(dc, enabled ? palette_.text : palette_.dim));
  static_cast<void>(SetBkColor(dc, field ? palette_.field : palette_.window));
  return std::bit_cast<LRESULT>(field ? field_brush_.get() : window_brush_.get());
}

}  // namespace qi::ui
