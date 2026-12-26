#pragma once

#include <memory>
#include <string>

#include "qi/common/expected.h"

namespace qi::services {

// A process's HANDLE, closed with this owner; null when Windows gave none.
using OwnedProcess = std::unique_ptr<void, void (*)(void*)>;

// Opens a folder or a URL with the program the shell associates with it, shows a file in its
// folder, or starts a program elevated. The ui library implements it (Win32Launcher, and
// ExplorerLauncher for an elevated run, which starts nothing with its own rights but this program),
// so no core library imports shell32. Blocks: services call it on a worker.
class Launcher {
 public:
  Launcher() = default;
  Launcher(const Launcher&) = delete;
  Launcher& operator=(const Launcher&) = delete;
  Launcher(Launcher&&) = delete;
  Launcher& operator=(Launcher&&) = delete;
  virtual ~Launcher() = default;

  [[nodiscard]] virtual Result<void> Open(const std::wstring& target) = 0;
  // Shows the folder of the file at `path`, a drive or UNC path, with the file selected. A path on
  // a server that does not answer holds the calling thread, which can be left blocked as
  // RunElevated's.
  [[nodiscard]] virtual Result<void> ShowInFolder(const std::wstring& path) = 0;
  // Starts `program` with `arguments` after the administrator prompt, which holds the calling
  // thread until it is answered: ERROR_CANCELLED when it is declined. The thread can be left
  // blocked in the call when the program ends, so it uses nothing but this object, which the
  // caller keeps by shared_ptr.
  [[nodiscard]] virtual Result<OwnedProcess> RunElevated(const std::wstring& program,
                                                         const std::wstring& arguments) = 0;
};

}  // namespace qi::services
