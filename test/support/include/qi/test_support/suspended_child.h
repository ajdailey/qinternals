#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <string>

namespace qi::test_support {

// A suspended process, terminated and closed on destruction: cmd.exe, which, resumed, waits for a
// command on a console of its own that no window shows, or that of another command line.
class SuspendedChild {
 public:
  explicit SuspendedChild(std::wstring command = L"cmd.exe /d /k") {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                       CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                       &info) != FALSE) {
      process_.reset(info.hProcess);
      thread_.reset(info.hThread);
      id_ = info.dwProcessId;
    }
  }
  SuspendedChild(const SuspendedChild&) = delete;
  SuspendedChild& operator=(const SuspendedChild&) = delete;
  SuspendedChild(SuspendedChild&&) = delete;
  SuspendedChild& operator=(SuspendedChild&&) = delete;
  ~SuspendedChild() { End(); }

  [[nodiscard]] bool started() const noexcept { return static_cast<bool>(process_); }
  [[nodiscard]] std::uint32_t id() const noexcept { return id_; }
  [[nodiscard]] HANDLE process() const noexcept { return process_.get(); }

  // False when the thread was not resumed.
  [[nodiscard]] bool Resume() const noexcept {
    return ResumeThread(thread_.get()) != static_cast<DWORD>(-1);
  }
  // Terminates the child, waits for it and closes both handles.
  void End() {
    if (process_) {
      static_cast<void>(TerminateProcess(process_.get(), 0));
      static_cast<void>(WaitForSingleObject(process_.get(), INFINITE));
    }
    process_.reset();
    thread_.reset();
  }

 private:
  wil::unique_handle process_;
  wil::unique_handle thread_;
  std::uint32_t id_ = 0;
};

}  // namespace qi::test_support
