#pragma once

#include <cstdint>
#include <optional>

#include "qi/common/expected.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

// ERROR_CTX_WINSTATION_ACCESS_DENIED: the process runs in another session than this program, whose
// counts GetGuiResources does not give.
inline constexpr std::uint32_t kErrorOtherSession = 7045;

// The GDI and USER object counts of a process (GetGuiResources). The call is in user32, which no
// core library imports: the ui library implements it (Win32GuiResources), and a program without
// windows uses UnavailableGuiResources (sources.h). Called on the ambient worker.
class GuiResources {
 public:
  GuiResources() = default;
  GuiResources(const GuiResources&) = delete;
  GuiResources& operator=(const GuiResources&) = delete;
  GuiResources(GuiResources&&) = delete;
  GuiResources& operator=(GuiResources&&) = delete;
  virtual ~GuiResources() = default;

  // `process` is a process HANDLE with PROCESS_QUERY_LIMITED_INFORMATION, open during the call;
  // `session` is its session, nullopt when the process list gives none.
  [[nodiscard]] virtual Result<GuiObjectCounts> Counts(void* process,
                                                       std::optional<std::uint32_t> session) = 0;
};

}  // namespace qi::snapshot
