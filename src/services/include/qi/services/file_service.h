#pragma once

#include <cstdint>
#include <string>

#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::services {

// What the shell does with a file a row names. Called on the controller thread; every result
// arrives there through the Dispatcher. Busy methods require a guard raising the busy count, as
// LogService's do.
class FileService {
 public:
  FileService() = default;
  FileService(const FileService&) = delete;
  FileService& operator=(const FileService&) = delete;
  FileService(FileService&&) = delete;
  FileService& operator=(FileService&&) = delete;
  virtual ~FileService() = default;

  // Busy, I/O pool: Launcher::ShowInFolder on an abandonable thread, at most one alive (ERROR_BUSY
  // while an earlier one is blocked); a failure is logged at WARN.
  [[nodiscard]] virtual Ticket OpenFileLocation(std::wstring path, std::uint64_t generation,
                                                BusyGuard busy, Completion<void> done) = 0;
};

}  // namespace qi::services
