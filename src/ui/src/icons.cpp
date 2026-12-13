#include "qi/ui/icons.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/window.h"

namespace qi::ui {
namespace {

// A faded icon keeps this share of its alpha.
constexpr unsigned kFadePercent = 40;

enum class Fade : std::uint8_t { kNo, kYes };
constexpr unsigned kPercent = 100;
constexpr unsigned kMaxChannel = 255;
constexpr int kBitsPerPixel = 32;
constexpr unsigned kAlphaShift = 24;
constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;

// The resource id of `icon` in the light ink; the dark ink is the next id.
[[nodiscard]] int LightId(UiIcon icon) noexcept {
  return IDI_UI_OPEN_LIGHT + (2 * static_cast<int>(icon));
}

// The icon's color pixels as straight-alpha BGRA, top-down; empty when they cannot be read.
[[nodiscard]] std::vector<std::uint32_t> PixelsOf(HICON icon, int side) {
  ICONINFO info{};
  if (GetIconInfo(icon, &info) == 0) {
    return {};
  }
  const wil::unique_hbitmap color(info.hbmColor);
  const wil::unique_hbitmap mask(info.hbmMask);
  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(side) *
                                    static_cast<std::size_t>(side));
  BITMAPINFO format{};
  format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  format.bmiHeader.biWidth = side;
  format.bmiHeader.biHeight = -side;  // Top-down.
  format.bmiHeader.biPlanes = 1;
  format.bmiHeader.biBitCount = kBitsPerPixel;
  format.bmiHeader.biCompression = BI_RGB;
  const wil::unique_hdc_window screen = wil::GetDC(nullptr);
  if (!color || !screen ||
      GetDIBits(screen.get(), color.get(), 0, static_cast<UINT>(side), pixels.data(), &format,
                DIB_RGB_COLORS) == 0) {
    return {};
  }
  return pixels;
}

// A 32-bit top-down DIB section of `pixels` (straight alpha), premultiplied, faded on request.
[[nodiscard]] wil::unique_hbitmap Bitmap(std::span<const std::uint32_t> pixels, int side,
                                         Fade fade) {
  BITMAPINFO format{};
  format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  format.bmiHeader.biWidth = side;
  format.bmiHeader.biHeight = -side;  // Top-down.
  format.bmiHeader.biPlanes = 1;
  format.bmiHeader.biBitCount = kBitsPerPixel;
  format.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  wil::unique_hbitmap bitmap(CreateDIBSection(nullptr, &format, DIB_RGB_COLORS, &bits, nullptr, 0));
  if (!bitmap || bits == nullptr) {
    return {};
  }
  const unsigned percent = fade == Fade::kYes ? kFadePercent : kPercent;
  const std::span<std::uint32_t> out(static_cast<std::uint32_t*>(bits), pixels.size());
  std::ranges::transform(pixels, out.begin(), [percent](std::uint32_t p) {
    const unsigned alpha = ((p >> kAlphaShift) & kMaxChannel) * percent / kPercent;
    const auto channel = [alpha, p](unsigned shift) {
      return ((p >> shift) & kMaxChannel) * alpha / kMaxChannel;
    };
    return (alpha << kAlphaShift) | (channel(kRedShift) << kRedShift) |
           (channel(kGreenShift) << kGreenShift) | channel(0);
  });
  return bitmap;
}

// `icon` with its alpha scaled to kFadePercent, as an icon the caller owns.
[[nodiscard]] wil::unique_hicon Faded(HICON icon, int side) {
  std::vector<std::uint32_t> pixels = PixelsOf(icon, side);
  if (pixels.empty()) {
    return {};
  }
  constexpr std::uint32_t kColorMask = 0x00FFFFFFU;
  for (std::uint32_t& p : pixels) {
    const unsigned alpha = ((p >> kAlphaShift) & kMaxChannel) * kFadePercent / kPercent;
    p = (p & kColorMask) | (alpha << kAlphaShift);
  }
  const wil::unique_hbitmap color(
      CreateBitmap(side, side, 1, kBitsPerPixel, static_cast<const void*>(pixels.data())));
  // A monochrome bitmap's rows are padded to 16 bits.
  constexpr int kRowBits = 16;
  const std::vector<std::uint8_t> zeros(static_cast<std::size_t>((side + kRowBits - 1) / kRowBits) *
                                            2 * static_cast<std::size_t>(side),
                                        0);
  const wil::unique_hbitmap mask(CreateBitmap(side, side, 1, 1, zeros.data()));
  ICONINFO info{
      .fIcon = TRUE, .xHotspot = 0, .yHotspot = 0, .hbmMask = mask.get(), .hbmColor = color.get()};
  return wil::unique_hicon(CreateIconIndirect(&info));
}

[[nodiscard]] wil::unique_hicon LoadSized(int id, int side) {
  HICON icon = nullptr;
  if (FAILED(
          LoadIconWithScaleDown(GetModuleHandleW(nullptr), ResourceName(id), side, side, &icon))) {
    return {};
  }
  return wil::unique_hicon(icon);
}

}  // namespace

IconCache::IconCache(int side) : side_(side) {
  for (std::size_t i = 0; i < kUiIconCount; ++i) {
    const int light = LightId(static_cast<UiIcon>(i));
    light_.icons.at(i) = LoadSized(light, side);
    dark_.icons.at(i) = LoadSized(light + 1, side);
  }
}

void IconCache::Prepare() {
  for (const bool dark : {false, true}) {
    static_cast<void>(StateImages(dark));
    static_cast<void>(HandleImages(dark));
    for (const bool faded : {false, true}) {
      static_cast<void>(ToolbarImages(dark, faded));
      for (std::size_t i = 0; i < kUiIconCount; ++i) {
        static_cast<void>(MenuBitmap(static_cast<UiIcon>(i), dark, faded));
      }
    }
  }
  prepared_ = true;
}

HBITMAP IconCache::MenuBitmap(UiIcon icon, bool dark, bool faded) {
  Ink& ink = InkFor(dark);
  const auto index = static_cast<std::size_t>(icon);
  wil::unique_hbitmap& slot = faded ? ink.faded_bitmaps.at(index) : ink.bitmaps.at(index);
  if (!slot && !prepared_ && ink.icons.at(index)) {
    const std::vector<std::uint32_t> pixels = PixelsOf(ink.icons.at(index).get(), side_);
    if (!pixels.empty()) {
      slot = Bitmap(pixels, side_, faded ? Fade::kYes : Fade::kNo);
    }
  }
  return slot.get();
}

HICON IconCache::Icon(UiIcon icon, bool dark) const {
  const auto& icons = dark ? dark_.icons : light_.icons;
  return icons.at(static_cast<std::size_t>(icon)).get();
}

HIMAGELIST IconCache::ToolbarImages(bool dark, bool faded) {
  Ink& ink = InkFor(dark);
  wil::unique_himagelist& owned = faded ? ink.faded_images : ink.images;
  if (owned || prepared_) {
    return owned.get();
  }
  owned.reset(ImageList_Create(side_, side_, ILC_COLOR32, static_cast<int>(kUiIconCount), 0));
  const HIMAGELIST list = owned.get();
  if (list == nullptr) {
    return nullptr;
  }
  for (const wil::unique_hicon& icon : ink.icons) {
    if (!icon) {
      static_cast<void>(ImageList_ReplaceIcon(list, -1, ink.icons.front().get()));
      continue;
    }
    if (faded) {
      const wil::unique_hicon dim = Faded(icon.get(), side_);
      static_cast<void>(ImageList_ReplaceIcon(list, -1, dim ? dim.get() : icon.get()));
    } else {
      static_cast<void>(ImageList_ReplaceIcon(list, -1, icon.get()));
    }
  }
  return list;
}

HIMAGELIST IconCache::StateImages(bool dark) {
  Ink& ink = InkFor(dark);
  if (ink.state_images || prepared_) {
    return ink.state_images.get();
  }
  ink.state_images.reset(
      ImageList_Create(side_, side_, ILC_COLOR32, static_cast<int>(kStateIconCount), 0));
  if (ink.state_images) {
    constexpr auto kFirst = static_cast<std::size_t>(UiIcon::kStateExiting);
    for (std::size_t i = kFirst; i < kFirst + kStateIconCount; ++i) {
      // An icon that did not load leaves its place to the generic one, so the others keep theirs.
      const HICON icon = ink.icons.at(i) ? ink.icons.at(i).get() : Icon(UiIcon::kProgram, dark);
      static_cast<void>(ImageList_ReplaceIcon(ink.state_images.get(), -1, icon));
    }
  }
  return ink.state_images.get();
}

HIMAGELIST IconCache::HandleImages(bool dark) {
  Ink& ink = InkFor(dark);
  if (ink.handle_images || prepared_) {
    return ink.handle_images.get();
  }
  ink.handle_images.reset(
      ImageList_Create(side_, side_, ILC_COLOR32, static_cast<int>(kHandleIconCount), 0));
  if (ink.handle_images) {
    constexpr auto kFirst = static_cast<std::size_t>(UiIcon::kHandleFile);
    for (std::size_t i = kFirst; i < kFirst + kHandleIconCount; ++i) {
      // As in StateImages: an icon that did not load leaves its place to the generic one.
      const HICON icon = ink.icons.at(i) ? ink.icons.at(i).get() : Icon(UiIcon::kProgram, dark);
      static_cast<void>(ImageList_ReplaceIcon(ink.handle_images.get(), -1, icon));
    }
  }
  return ink.handle_images.get();
}

std::size_t IconCache::handles() const noexcept {
  std::size_t count = 0;
  for (const Ink* ink : {&light_, &dark_}) {
    count += static_cast<std::size_t>(
        std::ranges::count_if(ink->icons, [](const auto& h) { return static_cast<bool>(h); }));
    count += static_cast<std::size_t>(
        std::ranges::count_if(ink->bitmaps, [](const auto& h) { return static_cast<bool>(h); }));
    count += static_cast<std::size_t>(std::ranges::count_if(
        ink->faded_bitmaps, [](const auto& h) { return static_cast<bool>(h); }));
    count += (ink->images ? 1U : 0U) + (ink->faded_images ? 1U : 0U) +
             (ink->state_images ? 1U : 0U) + (ink->handle_images ? 1U : 0U);
  }
  return count;
}

std::unique_ptr<IconCache> LoadStartIcons() {
  auto icons = std::make_unique<IconCache>(GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem()));
  icons->Prepare();
  return icons;
}

wil::unique_hicon AppIcon(int side, bool light_variant) {
  return LoadSized(light_variant ? IDI_APP_LIGHT : IDI_APP, side);
}

WindowIcons LoadWindowIcons(UINT dpi) {
  return {.dpi = dpi,
          .small_icon = AppIcon(GetSystemMetricsForDpi(SM_CXSMICON, dpi), false),
          .big_icon = AppIcon(GetSystemMetricsForDpi(SM_CXICON, dpi), false)};
}

WindowIcons SetWindowIcons(HWND window, WindowIcons ready) {
  const UINT dpi = GetDpiForWindow(window);
  WindowIcons icons = ready.dpi == dpi ? std::move(ready) : LoadWindowIcons(dpi);
  static_cast<void>(
      SendMessageW(window, WM_SETICON, ICON_SMALL, std::bit_cast<LPARAM>(icons.small_icon.get())));
  static_cast<void>(
      SendMessageW(window, WM_SETICON, ICON_BIG, std::bit_cast<LPARAM>(icons.big_icon.get())));
  return icons;
}

}  // namespace qi::ui
