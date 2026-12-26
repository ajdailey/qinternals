// qi.exe as a child process, for the admin tests of qi capture.

#pragma once

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/system_info.h"

namespace qi::cli::test {

// A console of its own for a QiProcess, without a window. Close sends CTRL_CLOSE_EVENT to the
// programs in it, as closing a terminal does.
class ScopedConsole {
 public:
  ScopedConsole() {
    constexpr COORD kSize{.X = 80, .Y = 25};
    constexpr DWORD kPipeBytes = DWORD{1} << 16U;  // More than the console ever writes: not read.
    wil::unique_handle input_read;
    wil::unique_handle output_write;
    EXPECT_NE(CreatePipe(&input_read, &input_write_, nullptr, 0), FALSE);
    EXPECT_NE(CreatePipe(&output_read_, &output_write, nullptr, kPipeBytes), FALSE);
    EXPECT_EQ(CreatePseudoConsole(kSize, input_read.get(), output_write.get(), 0, &console_), S_OK);
  }
  ScopedConsole(const ScopedConsole&) = delete;
  ScopedConsole& operator=(const ScopedConsole&) = delete;
  ScopedConsole(ScopedConsole&&) = delete;
  ScopedConsole& operator=(ScopedConsole&&) = delete;
  ~ScopedConsole() { Close(); }

  [[nodiscard]] HPCON get() const noexcept { return console_; }
  void Close() noexcept {
    if (console_ != nullptr) {
      ClosePseudoConsole(console_);
      console_ = nullptr;
    }
  }

 private:
  wil::unique_handle input_write_;
  wil::unique_handle output_read_;
  HPCON console_ = nullptr;
};

// qi.exe, beside this test executable, with its stdout and stderr on one pipe. It shares this
// process's console, or has `console`. Terminated when destroyed.
class QiProcess {
 public:
  explicit QiProcess(std::wstring_view arguments, const ScopedConsole* console = nullptr) {
    wil::unique_handle write_end;
    EXPECT_NE(CreatePipe(&read_end_, &write_end, nullptr, 0), FALSE);
    EXPECT_NE(SetHandleInformation(write_end.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT),
              FALSE);
    const DWORD attributes = console != nullptr ? 2 : 1;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, attributes, 0, &bytes);
    const wil::unique_process_heap memory(HeapAlloc(GetProcessHeap(), 0, bytes));
    auto* list = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.get());
    if (list == nullptr ||
        InitializeProcThreadAttributeList(list, attributes, 0, &bytes) == FALSE) {
      ADD_FAILURE() << "InitializeProcThreadAttributeList";
      return;
    }
    const auto delete_list = wil::scope_exit([list] { DeleteProcThreadAttributeList(list); });
    std::array<HANDLE, 1> inherited{write_end.get()};
    EXPECT_NE(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                        static_cast<void*>(inherited.data()), sizeof(inherited),
                                        nullptr, nullptr),
              FALSE);
    if (console != nullptr) {
      EXPECT_NE(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                          console->get(), sizeof(HPCON), nullptr, nullptr),
                FALSE);
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = write_end.get();
    startup.StartupInfo.hStdError = write_end.get();
    startup.lpAttributeList = list;
    const Result<std::wstring> folder = native::ExecutableFolder();
    const std::wstring image =
        (std::filesystem::path(folder.value_or(std::wstring())) / L"qi.exe").wstring();
    std::wstring line = std::format(L"\"{}\" {}", image, arguments);
    if (CreateProcessW(image.c_str(), line.data(), nullptr, nullptr, TRUE,
                       EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo,
                       &process_) == FALSE) {
      ADD_FAILURE() << "CreateProcessW(qi.exe): " << GetLastError();
      return;
    }
    FILETIME created{};
    FILETIME unused{};
    EXPECT_NE(GetProcessTimes(process_.hProcess, &created, &unused, &unused, &unused), FALSE);
    constexpr unsigned kLowBits = 32;
    key_ = {
        .pid = process_.dwProcessId,
        .create_time = (std::uint64_t{created.dwHighDateTime} << kLowBits) | created.dwLowDateTime};
  }
  QiProcess(const QiProcess&) = delete;
  QiProcess& operator=(const QiProcess&) = delete;
  QiProcess(QiProcess&&) = delete;
  QiProcess& operator=(QiProcess&&) = delete;
  ~QiProcess() { Kill(); }

  // Whether the output has `text` before `bound` passes or the process ends.
  [[nodiscard]] bool Prints(std::string_view text, std::chrono::milliseconds bound) {
    return Reads(bound, [this, text] { return output_.contains(text); });
  }
  // The exit code, once the process has ended and its output is read; nullopt past `bound`.
  [[nodiscard]] std::optional<DWORD> Ends(std::chrono::milliseconds bound) {
    if (process_.hProcess == nullptr) {
      return std::nullopt;
    }
    static_cast<void>(Reads(bound, [] { return false; }));
    DWORD code = STILL_ACTIVE;
    if (WaitForSingleObject(process_.hProcess, 0) != WAIT_OBJECT_0 ||
        GetExitCodeProcess(process_.hProcess, &code) == FALSE) {
      return std::nullopt;
    }
    return code;
  }
  void Kill() noexcept {
    if (process_.hProcess != nullptr) {
      TerminateProcess(process_.hProcess, 1);
      WaitForSingleObject(process_.hProcess, INFINITE);
    }
  }

  [[nodiscard]] const std::string& output() const noexcept { return output_; }
  // How many of its two capture sessions run now.
  [[nodiscard]] std::size_t Sessions() const {
    const Result<std::vector<std::wstring>> names = native::ListSessionNames();
    EXPECT_TRUE(names.has_value());
    const std::vector<std::wstring> running = names.value_or(std::vector<std::wstring>{});
    return static_cast<std::size_t>(
        std::ranges::count_if(std::array{L"capture", L"kernel"}, [&](const wchar_t* kind) {
          return std::ranges::contains(running, etw::SessionName(kind, key_));
        }));
  }

 private:
  // Reads the pipe until `done`, the process has ended with its output read, or `bound` passes.
  template <typename Done>
  [[nodiscard]] bool Reads(std::chrono::milliseconds bound, const Done& done) {
    constexpr DWORD kPollMilliseconds = 20;
    const auto deadline = std::chrono::steady_clock::now() + bound;
    while (process_.hProcess != nullptr) {
      const bool ended = WaitForSingleObject(process_.hProcess, 0) == WAIT_OBJECT_0;
      DWORD available = 0;
      while (PeekNamedPipe(read_end_.get(), nullptr, 0, nullptr, &available, nullptr) != FALSE &&
             available > 0) {
        std::vector<char> buffer(available);
        DWORD read = 0;
        if (ReadFile(read_end_.get(), buffer.data(), available, &read, nullptr) == FALSE) {
          break;
        }
        output_.append(buffer.data(), read);
      }
      if (done()) {
        return true;
      }
      if (ended || std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      WaitForSingleObject(process_.hProcess, kPollMilliseconds);
    }
    return false;
  }

  wil::unique_handle read_end_;
  wil::unique_process_information process_;
  ProcessKey key_{};
  std::string output_;
};

}  // namespace qi::cli::test
