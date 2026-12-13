#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/workers/operation.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::ui {

class Win32Dispatcher;

// The icon of the image file at `path`, `side` pixels square; null when the file has none or
// cannot be read. Blocks: called on a worker.
using ImageIconLoader = std::function<wil::unique_hicon(const std::wstring& path, int side)>;

// What GetDriveTypeW answers for a root such as C:\ or \\?\Volume{...}\.
using DriveTypeOf = std::function<UINT(const std::wstring& root)>;

// Whether the file at `path`, in Win32 form with or without the \\?\ prefix, is on a drive of this
// computer. A UNC path is not, and `drive_type` is not asked; nor is a DRIVE_REMOTE root, or a path
// without a root. Reads no file.
[[nodiscard]] bool OnLocalDrive(std::wstring_view path, const DriveTypeOf& drive_type);

// PrivateExtractIconsW, which takes the exact side and loads no shell extension. A path of
// MAX_PATH characters or more, its limit, has no icon; nor has one on a share or a mapped drive
// (OnLocalDrive), where the call could wait on a server past the shutdown join bound.
[[nodiscard]] wil::unique_hicon LoadImageIcon(const std::wstring& path, int side);

// Above the rows a screen shows.
inline constexpr std::size_t kImageIconEntries = 512;

struct ImageIconLimits {
  std::size_t entries = kImageIconEntries;
  std::size_t loads = 2;  // Of the I/O pool's threads, so a path that does not answer (a local
                          // one a filter driver holds) leaves the others free.
};

// The process list's small image list: the executables' own icons by path at one side, loaded on
// I/O workers in background mode, with the generic program icon at index 0 for a path not loaded
// yet or without an icon. Show names the rows on screen; only their icons load, and a path no
// longer on screen before its load started is dropped. The image list holds a copy of each icon,
// so the cache keeps no HICON; past the bound, the entry longest off screen gives up its slot.
//
// Confined to the UI thread. Loads run on `workers` and arrive through `dispatcher`; both outlive
// the cache. A result after Close, or of another side than the current one, is destroyed unused.
class ImageIconCache {
 public:
  // `loaded` runs after each new icon is in the list: the rows are to be painted again.
  ImageIconCache(workers::Workers& workers, Win32Dispatcher& dispatcher,
                 std::function<void()> loaded, ImageIconLoader loader = &LoadImageIcon,
                 ImageIconLimits limits = {});
  ImageIconCache(const ImageIconCache&) = delete;
  ImageIconCache& operator=(const ImageIconCache&) = delete;
  ImageIconCache(ImageIconCache&&) = delete;
  ImageIconCache& operator=(ImageIconCache&&) = delete;
  ~ImageIconCache() { Close(); }

  // Starts an image list of `side` pixels with `generic` at index 0 (null: the system's
  // application icon) and the `fixed` icons after it (FixedIndex), and returns the old list, to
  // destroy once no control uses it.
  [[nodiscard]] wil::unique_himagelist Reset(int side, HICON generic,
                                             std::span<const HICON> fixed = {});
  // Replaces the generic icon (a theme switch).
  void SetGeneric(HICON generic);
  // Replaces the fixed icons (a theme switch), as many as Reset placed.
  void SetFixed(std::span<const HICON> fixed);
  // The index of fixed icon `i` in images().
  [[nodiscard]] static constexpr int FixedIndex(std::size_t i) noexcept {
    return 1 + static_cast<int>(i);
  }
  // The image paths of the rows on screen; an empty one has no icon.
  void Show(const std::vector<std::wstring>& paths);
  // Cancels the loads and starts no more. Idempotent.
  void Close() noexcept;

  [[nodiscard]] HIMAGELIST images() const noexcept { return images_.get(); }
  [[nodiscard]] int side() const noexcept { return side_; }
  // `path`'s index in images(). Starts no load.
  [[nodiscard]] int IndexOf(std::wstring_view path) const;

  // For the tests: paths with a result, and loads submitted whose result has not arrived.
  [[nodiscard]] std::size_t entries() const noexcept { return entries_.size(); }
  [[nodiscard]] std::size_t loading() const noexcept { return loads_.size(); }

 private:
  struct Entry {
    int index = 0;           // 0: the generic icon.
    std::uint64_t used = 0;  // The last Show that named it.
  };
  struct Load {
    std::uint64_t id = 0;
    std::uint64_t generation = 0;
    std::wstring path;
    workers::OperationHandle handle;
  };

  void StartLoads();
  void Start(std::wstring path);
  void Loaded(std::uint64_t id, wil::unique_hicon icon);
  // Puts `icon` in a free slot, or in a new one at the end; 0 on failure.
  [[nodiscard]] int Place(HICON icon);
  // Drops the entry longest off screen, freeing its slot.
  void Evict();

  workers::Workers* workers_;
  Win32Dispatcher* dispatcher_;
  std::function<void()> loaded_;
  ImageIconLoader loader_;
  ImageIconLimits limits_;
  int side_ = 0;
  std::size_t fixed_ = 0;  // Fixed icons Reset placed.
  wil::unique_himagelist images_;
  std::map<std::wstring, Entry, std::less<>> entries_;
  std::vector<int> free_;  // Slots of evicted entries.
  std::set<std::wstring, std::less<>> visible_;
  std::vector<std::wstring> wanted_;  // On screen, no load started; the next one last.
  std::vector<Load> loads_;           // Submitted, at most limits_.loads.
  std::uint64_t shows_ = 0;
  std::uint64_t next_load_ = 0;
  std::uint64_t generation_ = 0;  // Moved by Reset.
  bool closed_ = false;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the cache.
};

}  // namespace qi::ui
