#include "layouts/wow64_check.h"

#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <stop_token>
#include <utility>
#include <vector>

#include "layouts/layout_check.h"

namespace qi::native::layouts {
namespace {

constexpr std::chrono::seconds kStartDeadline{10};
constexpr DWORD kPollMilliseconds = 50;
constexpr DWORD kExitWaitMilliseconds = 5000;

}  // namespace

Error CheckCanceled() { return Error::Win32(ERROR_CANCELLED, L"WOW64 layout check canceled"); }

std::optional<std::filesystem::path> Wow64CommandProcessor() {
  std::wstring directory(GetSystemWow64DirectoryW(nullptr, 0), L'\0');
  if (directory.empty()) {
    return std::nullopt;
  }
  directory.resize(GetSystemWow64DirectoryW(directory.data(), static_cast<UINT>(directory.size())));
  std::filesystem::path path = std::filesystem::path(directory) / L"cmd.exe";
  if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return std::nullopt;
  }
  return path;
}

Result<Wow64Child> Wow64Child::Start(const std::filesystem::path& image,
                                     const std::filesystem::path& directory) {
  Wow64Child child;
  child.command_line_ = std::format(L"\"{}\" /d /q /k echo.", image.wstring());
  // Both pipes start non-inheritable; only the child's ends become inheritable, and the handle
  // list passes only those to the child.
  wil::unique_handle input_read;
  wil::unique_handle output_write;
  if (CreatePipe(input_read.put(), child.input_write_.put(), nullptr, 0) == 0 ||
      CreatePipe(child.output_read_.put(), output_write.put(), nullptr, 0) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"CreatePipe"));
  }
  std::array<HANDLE, 2> inherited = {input_read.get(), output_write.get()};
  for (HANDLE handle : inherited) {
    if (SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, L"SetHandleInformation"));
    }
  }
  SIZE_T list_size = 0;
  static_cast<void>(InitializeProcThreadAttributeList(nullptr, 1, 0, &list_size));
  std::vector<std::byte> list_bytes(list_size);
  auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list_bytes.data());
  if (list == nullptr) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_DATA, L"InitializeProcThreadAttributeList size 0"));
  }
  if (InitializeProcThreadAttributeList(list, 1, 0, &list_size) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"InitializeProcThreadAttributeList"));
  }
  const auto delete_list =
      wil::scope_exit([list]() noexcept { DeleteProcThreadAttributeList(list); });
  if (UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                static_cast<void*>(inherited.data()), sizeof(inherited), nullptr,
                                nullptr) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"UpdateProcThreadAttribute(HANDLE_LIST)"));
  }
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = input_read.get();
  startup.StartupInfo.hStdOutput = output_write.get();
  startup.StartupInfo.hStdError = output_write.get();
  startup.lpAttributeList = list;
  wil::unique_process_information started;
  std::wstring mutable_command_line = child.command_line_;
  if (CreateProcessW(image.c_str(), mutable_command_line.data(), nullptr, nullptr, TRUE,
                     CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.c_str(),
                     &startup.StartupInfo, &started) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(
        Error::Win32(error, std::format(L"CreateProcessW({})", image.wstring())));
  }
  child.process_.reset(std::exchange(started.hProcess, nullptr));
  return child;
}

Wow64Child& Wow64Child::operator=(Wow64Child&& other) noexcept {
  if (this != &other) {
    Terminate();
    command_line_ = std::move(other.command_line_);
    input_write_ = std::move(other.input_write_);
    output_read_ = std::move(other.output_read_);
    process_ = std::move(other.process_);
  }
  return *this;
}

Wow64Child::~Wow64Child() { Terminate(); }

void Wow64Child::Terminate() noexcept {
  if (!process_) {
    return;
  }
  // A child that fails to end is left running; its handle still closes.
  static_cast<void>(TerminateProcess(process_.get(), 0));
  static_cast<void>(WaitForSingleObject(process_.get(), kExitWaitMilliseconds));
  process_.reset();
}

Result<void> Wow64Child::WaitUntilRunning(const std::stop_token& stop) const {
  const auto deadline = std::chrono::steady_clock::now() + kStartDeadline;
  for (;;) {
    if (stop.stop_requested()) {
      return std::unexpected(CheckCanceled());
    }
    DWORD available = 0;
    if (PeekNamedPipe(output_read_.get(), nullptr, 0, nullptr, &available, nullptr) == 0) {
      const DWORD error = GetLastError();  // ERROR_BROKEN_PIPE: the child exited.
      return std::unexpected(Error::Win32(error, L"PeekNamedPipe(WOW64 child output)"));
    }
    if (available > 0) {
      return {};
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected(
          Error::Win32(ERROR_TIMEOUT, L"no output from the WOW64 child within 10 s"));
    }
    Sleep(kPollMilliseconds);
  }
}

Result<void> RunWow64LayoutCheck(const PebLoaderOffsets& loader,
                                 const ProcessParametersOffsets& parameters,
                                 const std::stop_token& stop) {
  const std::optional<std::filesystem::path> image = Wow64CommandProcessor();
  if (!image) {
    return std::unexpected(Error::Win32(ERROR_NOT_SUPPORTED, L"WOW64 is not installed"));
  }
  // The child inherits this process's environment, so its SystemRoot entry is this process's.
  Result<DocumentedProcess> self = ThisProcess();
  if (!self) {
    return std::unexpected(self.error());
  }
  Result<Wow64Child> child = Wow64Child::Start(*image, image->parent_path());
  if (!child) {
    return std::unexpected(child.error());
  }
  if (Result<void> running = child->WaitUntilRunning(stop); !running) {
    return running;
  }
  const DocumentedProcess expected{.image_path = image->wstring(),
                                   .command_line = child->command_line(),
                                   .current_directory = image->parent_path().wstring(),
                                   .system_root = std::move(self->system_root)};
  if (Result<void> checked =
          CheckPebLoaderRow(child->process(), loader, ProcessWidth::kWow64, expected.image_path);
      !checked) {
    return checked;
  }
  return CheckProcessParametersRow(child->process(), parameters, ProcessWidth::kWow64, expected);
}

Result<Wow64Rows> CheckedWow64Rows(std::uint32_t build, const std::stop_token& stop) {
  const Wow64Rows rows{.loader = FindRow(PebLoaderRows(), build, ProcessWidth::kWow64),
                       .parameters = FindRow(ProcessParametersRows(), build, ProcessWidth::kWow64)};
  if (rows.loader == nullptr || rows.parameters == nullptr) {
    return std::unexpected(
        Error::Win32(ERROR_NOT_SUPPORTED, std::format(L"no WOW64 layout row for build {}", build)));
  }
  if (!Unverified(*rows.loader, build) && !Unverified(*rows.parameters, build)) {
    return rows;
  }
  static CachedCheck check;
  Result<void> checked = check.Get(
      [&rows, &stop] {
        return RunWow64LayoutCheck(rows.loader->offsets, rows.parameters->offsets, stop);
      },
      stop);
  if (!checked) {
    return std::unexpected(checked.error());
  }
  return rows;
}

}  // namespace qi::native::layouts
