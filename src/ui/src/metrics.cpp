#include "qi/ui/metrics.h"

#include <wil/resource.h>
#include <windows.h>

#include <bit>
#include <string>

#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {

Metrics Metrics::For(HWND window) { return For(window, GetDpiForWindow(window)); }

Metrics Metrics::For(HWND window, UINT dpi) {
  Metrics metrics;
  metrics.dpi = dpi;
  NONCLIENTMETRICSW nonclient{};
  nonclient.cbSize = sizeof(NONCLIENTMETRICSW);
  if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(NONCLIENTMETRICSW), &nonclient, 0,
                                 metrics.dpi) == 0) {
    nonclient.lfMessageFont = LOGFONTW{};
  }
  metrics.font.reset(CreateFontIndirectW(&nonclient.lfMessageFont));
  LOGFONTW bold = nonclient.lfMessageFont;
  bold.lfWeight = FW_BOLD;
  metrics.bold.reset(CreateFontIndirectW(&bold));
  const wil::unique_hdc_window dc = wil::GetDC(window);
  TEXTMETRICW text{};
  if (dc) {
    const auto selected = wil::SelectObject(dc.get(), metrics.font.get());
    static_cast<void>(GetTextMetricsW(dc.get(), &text));
  }
  metrics.text = text.tmHeight;
  metrics.gap = text.tmHeight / 2;
  metrics.row = text.tmHeight + (2 * (GetSystemMetricsForDpi(SM_CYEDGE, metrics.dpi) + 1));
  metrics.icon = GetSystemMetricsForDpi(SM_CXSMICON, metrics.dpi);
  return metrics;
}

void SetChildFonts(HWND window, HFONT font) {
  static_cast<void>(EnumChildWindows(
      window,
      [](HWND child, LPARAM value) -> BOOL {
        static_cast<void>(SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(value), TRUE));
        return TRUE;
      },
      std::bit_cast<LPARAM>(font)));
}

void LoadFontCaches() {
  NONCLIENTMETRICSW nonclient{};
  nonclient.cbSize = sizeof(NONCLIENTMETRICSW);
  const wil::unique_hdc dc(CreateCompatibleDC(nullptr));
  if (!dc || SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(NONCLIENTMETRICSW),
                                        &nonclient, 0, GetDpiForSystem()) == 0) {
    return;
  }
  const std::wstring text = Text(IDS_MENU_FILE);
  for (const LOGFONTW& wanted : {nonclient.lfMenuFont, nonclient.lfMessageFont}) {
    const wil::unique_hfont font(CreateFontIndirectW(&wanted));
    if (font) {
      const auto selected = wil::SelectObject(dc.get(), font.get());
      RECT measured{};
      static_cast<void>(DrawTextW(dc.get(), text.c_str(), static_cast<int>(text.size()), &measured,
                                  DT_CALCRECT | DT_SINGLELINE));
    }
  }
}

}  // namespace qi::ui
