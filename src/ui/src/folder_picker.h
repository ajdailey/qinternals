#pragma once

#include <windows.h>

#include <optional>
#include <string>

namespace qi::ui::detail {

// The shell's folder chooser (IFileOpenDialog with FOS_PICKFOLDERS) owned by `owner`, with its own
// message loop, opened at `start` when that is on a fixed or removable drive: the chosen folder's
// file-system path; nullopt when it is canceled or cannot show. UI thread, inside a COM apartment.
[[nodiscard]] std::optional<std::wstring> PickFolder(HWND owner, const std::wstring& title,
                                                     const std::wstring& start);

}  // namespace qi::ui::detail
