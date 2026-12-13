#include "qi/ui/image_icons.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/native/text.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::ui {
namespace {

constexpr int kGrow = 64;  // Images the list makes room for at a time.

// The root of `path` as GetDriveTypeW takes it; empty for a UNC path or one without a root.
[[nodiscard]] std::wstring RootOf(std::wstring_view path) {
  constexpr std::wstring_view kPrefix = LR"(\\?\)";
  constexpr std::wstring_view kUnc = LR"(UNC\)";
  const std::wstring_view prefix = path.starts_with(kPrefix) ? kPrefix : std::wstring_view();
  const std::wstring_view rest = path.substr(prefix.size());
  const bool unc = prefix.empty() ? rest.starts_with(LR"(\\)")
                                  : native::EqualsIgnoringCase(rest.substr(0, kUnc.size()), kUnc);
  const std::size_t end = rest.find(L'\\');
  if (unc || end == 0 || end == std::wstring_view::npos) {
    return {};
  }
  const std::wstring_view device = rest.substr(0, end);
  if (device.back() == L':') {
    return std::wstring(device) + L'\\';  // C:\, the prefix dropped.
  }
  // Only a prefixed path names another device, such as a volume.
  return prefix.empty() ? std::wstring() : std::wstring(prefix).append(device) + L'\\';
}

}  // namespace

bool OnLocalDrive(std::wstring_view path, const DriveTypeOf& drive_type) {
  const std::wstring root = RootOf(path);
  return !root.empty() && drive_type(root) != DRIVE_REMOTE;
}

wil::unique_hicon LoadImageIcon(const std::wstring& path, int side) {
  // The declaration reads MAX_PATH characters.
  std::array<wchar_t, MAX_PATH> name{};
  if (path.empty() || path.size() >= name.size() ||
      !OnLocalDrive(path, [](const std::wstring& root) { return GetDriveTypeW(root.c_str()); })) {
    return {};
  }
  std::ranges::copy(path, name.begin());
  HICON icon = nullptr;
  UINT id = 0;
  const UINT found = PrivateExtractIconsW(name.data(), 0, side, side, &icon, &id, 1, 0);
  // Of 0 icons, or 0xFFFFFFFF for a file not found, none is returned.
  return wil::unique_hicon(found == 1 ? icon : nullptr);
}

ImageIconCache::ImageIconCache(workers::Workers& workers, Win32Dispatcher& dispatcher,
                               std::function<void()> loaded, ImageIconLoader loader,
                               ImageIconLimits limits)
    : workers_(&workers),
      dispatcher_(&dispatcher),
      loaded_(std::move(loaded)),
      loader_(std::move(loader)),
      limits_(limits) {}

wil::unique_himagelist ImageIconCache::Reset(int side, HICON generic,
                                             std::span<const HICON> fixed) {
  wil::unique_himagelist images(ImageList_Create(side, side, ILC_COLOR32 | ILC_MASK, kGrow, kGrow));
  std::swap(images, images_);
  side_ = side;
  ++generation_;
  entries_.clear();
  free_.clear();
  wanted_.clear();
  visible_.clear();
  SetGeneric(generic);
  fixed_ = 0;
  if (images_) {
    for (const HICON icon : fixed) {
      // An icon that did not load keeps its place with the generic one, so the others keep theirs.
      const HICON placed = icon != nullptr ? icon : LoadIconW(nullptr, IDI_APPLICATION);
      static_cast<void>(ImageList_ReplaceIcon(images_.get(), -1, placed));
      ++fixed_;
    }
  }
  return images;
}

void ImageIconCache::SetFixed(std::span<const HICON> fixed) {
  if (!images_) {
    return;
  }
  for (std::size_t i = 0; i < fixed.size() && i < fixed_; ++i) {
    const HICON icon = *(fixed.begin() + static_cast<std::ptrdiff_t>(i));
    if (icon != nullptr) {
      static_cast<void>(ImageList_ReplaceIcon(images_.get(), FixedIndex(i), icon));
    }
  }
}

void ImageIconCache::SetGeneric(HICON generic) {
  if (!images_) {
    return;
  }
  const HICON icon = generic != nullptr ? generic : LoadIconW(nullptr, IDI_APPLICATION);
  const int index = ImageList_GetImageCount(images_.get()) == 0 ? -1 : 0;
  static_cast<void>(ImageList_ReplaceIcon(images_.get(), index, icon));
}

int ImageIconCache::IndexOf(std::wstring_view path) const {
  const auto found = entries_.find(path);
  return found == entries_.end() ? 0 : found->second.index;
}

void ImageIconCache::Show(const std::vector<std::wstring>& paths) {
  if (closed_) {
    return;
  }
  ++shows_;
  visible_.clear();
  wanted_.clear();
  for (const std::wstring& path : paths) {
    if (path.empty() || visible_.size() >= limits_.entries || !visible_.insert(path).second) {
      continue;
    }
    if (const auto found = entries_.find(path); found != entries_.end()) {
      found->second.used = shows_;
      continue;
    }
    const bool started = std::ranges::any_of(loads_, [this, &path](const Load& load) {
      return load.generation == generation_ && load.path == path;
    });
    if (!started) {
      wanted_.push_back(path);
    }
  }
  std::ranges::reverse(wanted_);  // The top row first.
  StartLoads();
}

void ImageIconCache::StartLoads() {
  while (!closed_ && loads_.size() < limits_.loads && !wanted_.empty()) {
    std::wstring path = std::move(wanted_.back());
    wanted_.pop_back();
    Start(std::move(path));
  }
}

void ImageIconCache::Start(std::wstring path) {
  const std::uint64_t id = ++next_load_;
  workers::OperationHandle handle = workers_->Submit(
      workers::Pool::kIo, L"image icon",
      [this, id, path, side = side_, loader = loader_, dispatcher = dispatcher_,
       alive = std::weak_ptr<int>(alive_)](const std::stop_token& /*stop*/) {
        wil::unique_hicon icon;
        try {
          icon = loader(path, side);
        } catch (...) {
          dispatcher->Failed(L"image icon load");  // No icon: the generic one stays.
        }
        // Dropped with the dispatcher closed: `icon` is destroyed on this thread.
        dispatcher->Post(L"image icon", [this, id, alive, icon = std::move(icon)]() mutable {
          if (!alive.expired()) {
            Loaded(id, std::move(icon));
          }
        });
      },
      workers::Priority::kLazy);
  loads_.push_back(
      {.id = id, .generation = generation_, .path = std::move(path), .handle = std::move(handle)});
}

void ImageIconCache::Loaded(std::uint64_t id, wil::unique_hicon icon) {
  const auto found = std::ranges::find(loads_, id, &Load::id);
  if (closed_ || found == loads_.end()) {
    return;
  }
  const Load load = std::move(*found);
  loads_.erase(found);
  const bool visible = visible_.contains(load.path);
  // At the bound, a path scrolled away meanwhile gives up its result rather than a shown row's.
  if (load.generation == generation_ && (visible || entries_.size() < limits_.entries)) {
    if (entries_.size() >= limits_.entries) {
      Evict();
    }
    const int index = icon ? Place(icon.get()) : 0;
    entries_.insert_or_assign(load.path, Entry{.index = index, .used = visible ? shows_ : 0});
    if (index != 0 && loaded_) {
      loaded_();
    }
  }
  StartLoads();
}

int ImageIconCache::Place(HICON icon) {
  if (!free_.empty()) {
    const int slot = free_.back();
    if (ImageList_ReplaceIcon(images_.get(), slot, icon) != slot) {
      return 0;
    }
    free_.pop_back();
    return slot;
  }
  return std::max(ImageList_ReplaceIcon(images_.get(), -1, icon), 0);
}

void ImageIconCache::Evict() {
  // Called for a path on screen without an entry. Show admits at most limits_.entries paths, so
  // one entry at least is off screen.
  const auto oldest =
      std::ranges::min_element(entries_, {}, [](const auto& entry) { return entry.second.used; });
  if (oldest == entries_.end()) {
    return;
  }
  if (oldest->second.index != 0) {
    free_.push_back(oldest->second.index);
  }
  entries_.erase(oldest);
}

void ImageIconCache::Close() noexcept {
  closed_ = true;
  for (const Load& load : loads_) {
    load.handle.Cancel();
  }
}

}  // namespace qi::ui
