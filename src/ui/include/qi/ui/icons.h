#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace qi::ui {

// The UI icons (assets/icons/ui), one per command family; ui_icons.rc holds each in both inks.
enum class UiIcon : std::uint8_t {
  kOpen,
  kSave,
  kCapture,
  kAutoscroll,
  kPause,
  kClear,
  kFilter,
  kHighlight,
  kFind,
  kUnlock,
  kProperties,
  kKill,
  kHelp,
  kAbout,
  kQuit,
  kChecked,
  kUnchecked,
  kCopy,
  kRefresh,
  kProgram,  // A process's image icon until its own loads.
  kShield,
  kColumns,
  kStateExiting,  // The highlight categories' state icons, in HighlightCategory order.
  kStateNew,
  kStateSuspended,
  kStateProtected,
  kStatePacked,
  kStatePackaged,
  kStateJob,
  kStateService,
  kStateDotNet,
  kStateOwn,
  kHandleFile,  // The handle types' icons (assets/icons/handle): one hue per theme each, not the
                // ink.
  kHandleDirectory,
  kHandleKey,
  kHandleProcess,
  kHandleThread,
  kHandleEvent,
  kHandleMutant,
  kHandleSection,
  kHandleToken,
  kHandleAlpcPort,
  kHandleOther,  // Every other type.
};
inline constexpr std::size_t kUiIconCount = 43;
inline constexpr std::size_t kStateIconCount = 10;
inline constexpr std::size_t kHandleIconCount = 11;

// A window's UI icons at one side in pixels, both inks, loaded from the executable's resources
// once (LoadIconWithScaleDown). The menu bitmaps (32-bit premultiplied, plain and faded) and the
// toolbar image lists are made by Prepare or on first use and kept, so a theme switch swaps
// handles the cache already holds and a switch back creates none. Once prepared, MenuBitmap,
// ToolbarImages and StateImages create nothing, allocate nothing and do not throw; a handle Prepare
// could not make stays null. Every handle is released with the cache: keep it until every menu item
// and toolbar holds handles of its replacement. Built and prepared on any thread, then used on the
// UI thread; one never used can be destroyed on any thread.
class IconCache {
 public:
  explicit IconCache(int side);
  IconCache(const IconCache&) = delete;
  IconCache& operator=(const IconCache&) = delete;
  IconCache(IconCache&&) = delete;
  IconCache& operator=(IconCache&&) = delete;
  ~IconCache() = default;

  [[nodiscard]] int side() const noexcept { return side_; }
  // Makes every menu bitmap and image list of both inks now.
  void Prepare();
  [[nodiscard]] bool prepared() const noexcept { return prepared_; }
  // A menu item bitmap of `icon` in the ink of a dark or light theme; faded for a disabled item.
  // Null when the resource did not load.
  [[nodiscard]] HBITMAP MenuBitmap(UiIcon icon, bool dark, bool faded);
  // The icon itself, which the cache owns. Null when the resource did not load.
  [[nodiscard]] HICON Icon(UiIcon icon, bool dark) const;
  // Every icon in UiIcon order, as the toolbar's image list (faded: its disabled list).
  [[nodiscard]] HIMAGELIST ToolbarImages(bool dark, bool faded);
  // The state icons alone, in order: a process list's state image list, whose image i + 1 is icon
  // i.
  [[nodiscard]] HIMAGELIST StateImages(bool dark);
  // The handle type icons alone, in order from kHandleFile: image i is icon i.
  [[nodiscard]] HIMAGELIST HandleImages(bool dark);
  // Handles the cache holds now: icons, menu bitmaps and image lists.
  [[nodiscard]] std::size_t handles() const noexcept;

 private:
  struct Ink {
    std::array<wil::unique_hicon, kUiIconCount> icons;
    std::array<wil::unique_hbitmap, kUiIconCount> bitmaps;
    std::array<wil::unique_hbitmap, kUiIconCount> faded_bitmaps;
    wil::unique_himagelist images;
    wil::unique_himagelist faded_images;
    wil::unique_himagelist state_images;
    wil::unique_himagelist handle_images;
  };
  [[nodiscard]] Ink& InkFor(bool dark) noexcept { return dark ? dark_ : light_; }

  int side_;
  bool prepared_ = false;
  Ink light_;
  Ink dark_;
};

// The UI icons at the small icon side of the system DPI, prepared: the start-up worker loads them
// before the main window exists. The window uses them when its own DPI gives the same side.
[[nodiscard]] std::unique_ptr<IconCache> LoadStartIcons();

// The program icon at `side` pixels: the standard variant, or About's Light variant.
[[nodiscard]] wil::unique_hicon AppIcon(int side, bool light_variant);

// A window's small and large icons for one DPI.
struct WindowIcons {
  UINT dpi = 0;
  wil::unique_hicon small_icon;
  wil::unique_hicon big_icon;
};
// Loaded from the executable's resources, on any thread.
[[nodiscard]] WindowIcons LoadWindowIcons(UINT dpi);
// Sets `window`'s icons for its DPI, `ready` when they are of that DPI, and returns them; the
// caller owns them for the window's life. A dialog copies its owner's (WM_GETICON) instead.
[[nodiscard]] WindowIcons SetWindowIcons(HWND window, WindowIcons ready = {});

}  // namespace qi::ui
