#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::services {

// The project page About links to, and the only URL it opens.
inline constexpr std::wstring_view kProjectUrl = L"https://github.com/ajdailey/qinternals";

using AboutLines = std::shared_ptr<const std::vector<std::wstring>>;

// The facts About shows. Called on the controller thread; every result arrives there through the
// Dispatcher. Busy methods require a guard raising the busy count, as LogService's do.
class AboutService {
 public:
  AboutService() = default;
  AboutService(const AboutService&) = delete;
  AboutService& operator=(const AboutService&) = delete;
  AboutService(AboutService&&) = delete;
  AboutService& operator=(AboutService&&) = delete;
  virtual ~AboutService() = default;

  // Busy, I/O pool: the title line, then one line per runtime fact (startup::FormatAbout).
  [[nodiscard]] virtual Ticket ReadAbout(std::uint64_t generation, BusyGuard busy,
                                         Completion<AboutLines> done) = 0;
  // Busy, I/O pool: opens kProjectUrl in the shell; a failure is logged at WARN.
  [[nodiscard]] virtual Ticket OpenProjectPage(std::uint64_t generation, BusyGuard busy,
                                               Completion<void> done) = 0;
};

}  // namespace qi::services
