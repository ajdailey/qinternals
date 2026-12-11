#pragma once

#include <cstdint>
#include <optional>

#include "qi/common/expected.h"
#include "qi/snapshot/gui_resources.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::ui {

// The GuiResources of qinternals.exe: GetGuiResources, which needs a process of the current
// session (Documented), so another session's process fails with kErrorOtherSession and no call is
// made. Blocks on no other thread; the ambient worker calls it, never the UI thread.
class Win32GuiResources final : public snapshot::GuiResources {
 public:
  Win32GuiResources();
  [[nodiscard]] Result<snapshot::GuiObjectCounts> Counts(
      void* process, std::optional<std::uint32_t> session) override;

 private:
  std::optional<std::uint32_t> session_;  // This program's; nullopt when it could not be read.
};

}  // namespace qi::ui
