#include "folder_picker.h"

// clang-format off
#include <windows.h>  // First: the shell headers need its types.
#include <shobjidl_core.h>
// clang-format on

#include <wil/com.h>
#include <wil/resource.h>

#include <optional>
#include <string>

namespace qi::ui::detail {

std::optional<std::wstring> PickFolder(HWND owner, const std::wstring& title,
                                       const std::wstring& start) {
  wil::com_ptr_nothrow<IFileOpenDialog> picker;
  if (FAILED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(picker.put())))) {
    return std::nullopt;
  }
  FILEOPENDIALOGOPTIONS options = 0;
  if (FAILED(picker->GetOptions(&options)) ||
      FAILED(picker->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                                FOS_PATHMUSTEXIST)) ||
      FAILED(picker->SetTitle(title.c_str()))) {
    return std::nullopt;
  }
  // A fixed or removable drive only: a share, a mapped network letter included, could hold the UI
  // thread while the shell parses it. A folder that does not exist leaves the shell's own choice.
  const bool drive = start.size() > 2 && start.at(1) == L':' && start.at(2) == L'\\';
  const UINT type = drive ? GetDriveTypeW(start.substr(0, 3).c_str()) : DRIVE_UNKNOWN;
  const bool local = type == DRIVE_FIXED || type == DRIVE_REMOVABLE;
  wil::com_ptr_nothrow<IShellItem> folder;
  if (local &&
      SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(folder.put())))) {
    static_cast<void>(picker->SetFolder(folder.get()));
  }
  if (FAILED(picker->Show(owner))) {
    return std::nullopt;
  }
  wil::com_ptr_nothrow<IShellItem> item;
  wil::unique_cotaskmem_string path{};
  if (FAILED(picker->GetResult(item.put())) ||
      FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, path.put()))) {
    return std::nullopt;
  }
  return std::wstring(path.get());
}

}  // namespace qi::ui::detail
