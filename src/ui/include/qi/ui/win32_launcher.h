#pragma once

#include <string>

#include "qi/common/expected.h"
#include "qi/services/launcher.h"

namespace qi::ui {

// services::Launcher through the shell: ShellExecuteExW "open" on the target with
// SEE_MASK_NOASYNC, inside a COM apartment the call initializes and releases. What opens has this
// run's rights: an elevated run uses ExplorerLauncher (MakeLauncher). Blocks: the services call it
// on a worker.
class Win32Launcher final : public services::Launcher {
 public:
  [[nodiscard]] Result<void> Open(const std::wstring& target) override;
  // SHParseDisplayName, then SHOpenFolderAndSelectItems on the item ID list, in an apartment as
  // Open's.
  [[nodiscard]] Result<void> ShowInFolder(const std::wstring& path) override;
  // ShellExecuteExW "runas". The prompt is owned by this program's foreground window, if it has
  // one: without an owner Windows can leave the prompt flashing in the taskbar.
  [[nodiscard]] Result<services::OwnedProcess> RunElevated(const std::wstring& program,
                                                           const std::wstring& arguments) override;
};

}  // namespace qi::ui
