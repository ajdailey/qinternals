#pragma once

#include <memory>
#include <string>

#include "qi/common/expected.h"
#include "qi/services/launcher.h"

namespace qi::ui {

// services::Launcher for an elevated run. Open and ShowInFolder have the desktop's Explorer start
// the program (the ShellExecute method of its automation object), so what opens has the desktop's
// rights and not this run's. They fail, and start nothing, when no Explorer answers. Success means
// that Explorer took the request: it reports no failure to open. With User Account Control off
// Explorer is itself elevated, and so is what it starts.
//
// Blocks: an Explorer that does not answer holds the calling thread (services::Launcher).
class ExplorerLauncher final : public services::Launcher {
 public:
  ExplorerLauncher();
  ExplorerLauncher(const ExplorerLauncher&) = delete;
  ExplorerLauncher& operator=(const ExplorerLauncher&) = delete;
  ExplorerLauncher(ExplorerLauncher&&) = delete;
  ExplorerLauncher& operator=(ExplorerLauncher&&) = delete;
  ~ExplorerLauncher() override;

  [[nodiscard]] Result<void> Open(const std::wstring& target) override;
  // explorer.exe /select with the path in quotation marks; ERROR_INVALID_NAME for a path that holds
  // one.
  [[nodiscard]] Result<void> ShowInFolder(const std::wstring& path) override;
  // Win32Launcher's: this run's own program.
  [[nodiscard]] Result<services::OwnedProcess> RunElevated(const std::wstring& program,
                                                           const std::wstring& arguments) override;

 private:
  std::unique_ptr<services::Launcher> direct_;
};

// The launcher of a run: Win32Launcher for one that is known to have no administrator rights,
// ExplorerLauncher for an elevated one and for one whose elevation could not be read.
[[nodiscard]] std::shared_ptr<services::Launcher> MakeLauncher(const Result<bool>& elevated);

}  // namespace qi::ui
