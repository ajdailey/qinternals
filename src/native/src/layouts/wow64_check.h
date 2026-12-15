#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::native::layouts {

// SysWOW64\cmd.exe; nullopt where WOW64 is not installed (Server Core can omit it).
[[nodiscard]] std::optional<std::filesystem::path> Wow64CommandProcessor();

// A 32-bit cmd.exe started in `directory` with this process's environment. It prints one line to
// an output pipe, then waits on an input pipe; the two pipe ends are the only handles it
// inherits. The destructor terminates the child and waits up to 5 s for it to exit; the handles
// close on every path.
class Wow64Child {
 public:
  // Fails with the error of the pipe, attribute list or CreateProcessW call.
  [[nodiscard]] static Result<Wow64Child> Start(const std::filesystem::path& image,
                                                const std::filesystem::path& directory);

  Wow64Child(Wow64Child&& other) noexcept = default;
  Wow64Child& operator=(Wow64Child&& other) noexcept;
  Wow64Child(const Wow64Child&) = delete;
  Wow64Child& operator=(const Wow64Child&) = delete;
  ~Wow64Child();

  [[nodiscard]] HANDLE process() const noexcept { return process_.get(); }
  [[nodiscard]] const std::wstring& command_line() const noexcept { return command_line_; }

  // Polls the output pipe until the child has printed, which follows its static imports, up to
  // 10 s. Blocks; call from a worker.
  [[nodiscard]] Result<void> WaitUntilRunning(const std::stop_token& stop = {}) const;

 private:
  Wow64Child() = default;
  void Terminate() noexcept;

  std::wstring command_line_;
  wil::unique_handle input_write_;
  wil::unique_handle output_read_;
  wil::unique_handle process_;
};

// Starts a Wow64Child and compares it, read through the two rows, with the values it was
// started with (CheckPebLoaderRow, CheckProcessParametersRow). Fails with ERROR_NOT_SUPPORTED
// when WOW64 is not installed, and CheckCanceled once `stop` is requested. Blocks for up to 15 s;
// call from a worker.
[[nodiscard]] Result<void> RunWow64LayoutCheck(const PebLoaderOffsets& loader,
                                               const ProcessParametersOffsets& parameters,
                                               const std::stop_token& stop = {});

// The failure of a check its stop token ended.
[[nodiscard]] Error CheckCanceled();

// The result of one check, shared by every call.
inline constexpr std::chrono::milliseconds kCheckPoll{50};
class CachedCheck {
 public:
  // The check's result: runs it on the first call and keeps the result, but for one a stop
  // canceled, which the next call runs again. A call during another's check waits for it, or fails
  // with ERROR_CANCELLED once `stop` is requested.
  template <typename Check>
  [[nodiscard]] Result<void> Get(Check check, const std::stop_token& stop = {}) {
    std::unique_lock lock(mutex_, std::defer_lock);
    while (!lock.try_lock_for(kCheckPoll)) {
      if (stop.stop_requested()) {
        return std::unexpected(CheckCanceled());
      }
    }
    if (!result_) {
      if (stop.stop_requested()) {  // Also after a wait for a check that was canceled.
        return std::unexpected(CheckCanceled());
      }
      Result<void> checked = check();
      if (!checked && checked.error() == CheckCanceled()) {
        return checked;
      }
      result_ = std::move(checked);
    }
    return *result_;
  }

 private:
  std::timed_mutex mutex_;  // Held during the check; guards result_.
  std::optional<Result<void>> result_;
};

// The WOW64 rows for `build`, for a WOW64 read. On a build missing from either row's verified
// list the first call runs RunWow64LayoutCheck and every call returns its result, cached for the
// process; concurrent callers wait for the first. `stop` ends the wait and the check. Fails with
// ERROR_NOT_SUPPORTED when no row covers the build. Blocks for up to 15 s; call from a worker.
struct Wow64Rows {
  const LayoutRow<PebLoaderOffsets>* loader = nullptr;
  const LayoutRow<ProcessParametersOffsets>* parameters = nullptr;
};
[[nodiscard]] Result<Wow64Rows> CheckedWow64Rows(std::uint32_t build,
                                                 const std::stop_token& stop = {});

}  // namespace qi::native::layouts
