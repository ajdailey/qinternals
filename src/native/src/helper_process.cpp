#include "helper_process.h"

#include <algorithm>
#include <array>
#include <bit>
#include <expected>
#include <format>
#include <iterator>
#include <utility>
#include <vector>

// sddl.h needs windows.h first.
#include <sddl.h>

#include "low_token.h"
#include "process_shield.h"
#include "qi/native/elevation.h"
#include "qi/native/processes.h"
#include "qi/native/system_info.h"
#include "qi/native/text.h"

namespace qi::native {
namespace {

constexpr std::array kKeptVariables{
#ifdef __SANITIZE_ADDRESS__
    std::wstring_view(L"Path"),  // The program imports the sanitizer's runtime from there.
#endif
    std::wstring_view(L"SystemRoot"), std::wstring_view(L"SystemDrive"),
    std::wstring_view(L"windir")};

constexpr DWORD kUiLimits = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
                            JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                            JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                            JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;

[[nodiscard]] std::unexpected<Error> Failed(std::wstring operation) {
  const DWORD error = GetLastError();
  return std::unexpected(Error::Win32(error, std::move(operation)));
}

struct Pipe {
  wil::unique_hfile read;
  wil::unique_hfile write;
};

// An anonymous pipe that inherits nothing. `bytes` is advice to the system: it bounds no write.
[[nodiscard]] Result<Pipe> MakePipe(std::size_t bytes) {
  Pipe pipe;
  if (CreatePipe(pipe.read.put(), pipe.write.put(), nullptr, static_cast<DWORD>(bytes)) == FALSE) {
    return Failed(L"CreatePipe");
  }
  return pipe;
}

[[nodiscard]] Result<wil::unique_handle> MakeJob(std::size_t most_memory) {
  wil::unique_handle job(CreateJobObjectW(nullptr, nullptr));
  if (!job) {
    return Failed(L"CreateJobObjectW");
  }
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags =
      JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
      JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
  limits.BasicLimitInformation.ActiveProcessLimit = 1;
  limits.ProcessMemoryLimit = most_memory;
  if (SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits,
                              sizeof(limits)) == FALSE) {
    return Failed(L"SetInformationJobObject");
  }
  // Inside another job the helper could not be assigned to one with UI limits.
  const Result<bool> in_job = ProcessHandle::Current().InJob();
  if (!in_job) {
    return std::unexpected(in_job.error());
  }
  JOBOBJECT_BASIC_UI_RESTRICTIONS ui{.UIRestrictionsClass = kUiLimits};
  if (!*in_job &&
      SetInformationJobObject(job.get(), JobObjectBasicUIRestrictions, &ui, sizeof(ui)) == FALSE) {
    return Failed(L"SetInformationJobObject(UI limits)");
  }
  return job;
}

[[nodiscard]] DWORD64 Mitigations(WindowCalls window_calls) noexcept {
  DWORD64 policies = PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON;
#ifndef __SANITIZE_ADDRESS__
  // The sanitizer writes code and loads a runtime of its own.
  policies |= PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON |
              PROCESS_CREATION_MITIGATION_POLICY_BLOCK_NON_MICROSOFT_BINARIES_ALWAYS_ON;
#endif
  if (window_calls == WindowCalls::kRefused) {
    policies |= PROCESS_CREATION_MITIGATION_POLICY_WIN32K_SYSTEM_CALL_DISABLE_ALWAYS_ON;
  }
  return policies;
}

// A PROC_THREAD_ATTRIBUTE_LIST. The values set must live until the process is created.
class AttributeList {
 public:
  [[nodiscard]] static Result<AttributeList> Make(DWORD count) {
    SIZE_T size = 0;
    static_cast<void>(InitializeProcThreadAttributeList(nullptr, count, 0, &size));
    AttributeList list;
    list.bytes_.resize(size);
    if (size == 0 || InitializeProcThreadAttributeList(list.get(), count, 0, &size) == FALSE) {
      list.bytes_.clear();
      return Failed(L"InitializeProcThreadAttributeList");
    }
    return list;
  }

  AttributeList(AttributeList&& other) noexcept : bytes_(std::exchange(other.bytes_, {})) {}
  AttributeList& operator=(AttributeList&&) = delete;
  AttributeList(const AttributeList&) = delete;
  AttributeList& operator=(const AttributeList&) = delete;
  ~AttributeList() {
    if (!bytes_.empty()) {
      DeleteProcThreadAttributeList(get());
    }
  }

  [[nodiscard]] LPPROC_THREAD_ATTRIBUTE_LIST get() noexcept {
    return reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes_.data());
  }
  [[nodiscard]] Result<void> Set(DWORD_PTR attribute, void* value, SIZE_T size) {
    if (UpdateProcThreadAttribute(get(), 0, attribute, value, size, nullptr, nullptr) == FALSE) {
      return Failed(std::format(L"UpdateProcThreadAttribute(0x{:X})", attribute));
    }
    return {};
  }

 private:
  AttributeList() = default;

  std::vector<std::byte> bytes_;
};

// The access list of an elevated run's helper and its thread. The helper holds a handle of an image
// that only administrators may be able to read, and by default the user's other programs could
// open it and copy that handle. Null, the default list, for an unelevated run: such a program has
// the user's rights itself.
[[nodiscard]] Result<wil::unique_hlocal_security_descriptor> HelperSecurity() {
  wil::unique_hlocal_security_descriptor descriptor;
  const Result<Elevation> elevation = QueryElevation();
  if (!elevation) {
    return std::unexpected(elevation.error());
  }
  if (elevation->elevated && ConvertStringSecurityDescriptorToSecurityDescriptorW(
                                 L"O:BAG:BAD:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1,
                                 descriptor.put(), nullptr) == FALSE) {
    return Failed(L"helper security descriptor");
  }
  return descriptor;
}

[[nodiscard]] Result<std::wstring> HelperEnvironment() {
  const wil::unique_environstrings_ptr block(GetEnvironmentStringsW());
  if (!block) {
    return Failed(L"GetEnvironmentStringsW");
  }
  return KeptEnvironment(block.get());
}

[[nodiscard]] Result<std::wstring> SystemFolder() {
  std::wstring folder(GetSystemDirectoryW(nullptr, 0), L'\0');
  const UINT written = GetSystemDirectoryW(folder.data(), static_cast<UINT>(folder.size()));
  if (written == 0 || written >= folder.size()) {
    return Failed(L"GetSystemDirectoryW");
  }
  folder.resize(written);
  return folder;
}

// Creates the process suspended.
[[nodiscard]] Result<wil::unique_process_information> Create(const HelperStart& start,
                                                             HANDLE requests, HANDLE replies) {
  const Result<wil::unique_handle> token = MakeLowToken();
  if (!token) {
    return std::unexpected(token.error());
  }
  const Result<wil::unique_hlocal_security_descriptor> descriptor = HelperSecurity();
  if (!descriptor) {
    return std::unexpected(descriptor.error());
  }
  const Result<std::wstring> program = ExecutablePath();
  if (!program) {
    return std::unexpected(program.error());
  }
  Result<std::wstring> environment = HelperEnvironment();
  if (!environment) {
    return std::unexpected(environment.error());
  }
  const Result<std::wstring> folder = SystemFolder();
  if (!folder) {
    return std::unexpected(folder.error());
  }

  std::array<HANDLE, 2> inherited{requests, replies};
  for (HANDLE handle : inherited) {
    if (SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) == FALSE) {
      return Failed(L"SetHandleInformation");
    }
  }
  DWORD64 mitigations = Mitigations(start.window_calls);
  DWORD children = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
  constexpr DWORD kAttributes = 3;
  Result<AttributeList> attributes = AttributeList::Make(kAttributes);
  if (!attributes) {
    return std::unexpected(attributes.error());
  }
  const Result<void> set = attributes
                               ->Set(PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     static_cast<void*>(inherited.data()), sizeof(inherited))
                               .and_then([&] {
                                 return attributes->Set(PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                                                        &mitigations, sizeof(mitigations));
                               })
                               .and_then([&] {
                                 return attributes->Set(PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY,
                                                        &children, sizeof(children));
                               });
  if (!set) {
    return std::unexpected(set.error());
  }

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = requests;
  startup.StartupInfo.hStdOutput = replies;
  startup.lpAttributeList = attributes->get();
  SECURITY_ATTRIBUTES security{.nLength = sizeof(security),
                               .lpSecurityDescriptor = descriptor->get(),
                               .bInheritHandle = FALSE};
  SECURITY_ATTRIBUTES* const own_security = *descriptor ? &security : nullptr;
  std::wstring command = std::format(L"\"{}\" {}", *program, start.arguments);
  // Without a console, which would be a second process. The default error mode, not this process's.
  constexpr DWORD kFlags = CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | DETACHED_PROCESS |
                           CREATE_DEFAULT_ERROR_MODE | CREATE_UNICODE_ENVIRONMENT;
  wil::unique_process_information created;
  if (CreateProcessAsUserW(token->get(), program->c_str(), command.data(), own_security,
                           own_security, TRUE, kFlags, static_cast<void*>(environment->data()),
                           folder->c_str(), &startup.StartupInfo, &created) == FALSE) {
    return Failed(std::format(L"CreateProcessAsUserW({})", *program));
  }
  return created;
}

}  // namespace

std::wstring KeptEnvironment(const wchar_t* block) {
  std::wstring kept;
  // "name=value" strings, each NUL-terminated, ended by an empty one.
  for (const wchar_t* next = block; *next != L'\0';) {
    const std::wstring_view entry(next);
    // A drive's current folder is a variable whose name starts with '=': never a kept one.
    const std::wstring_view name = entry.substr(0, entry.find(L'='));
    if (std::ranges::any_of(kKeptVariables, [name](std::wstring_view variable) {
          return EqualsIgnoringCase(name, variable);
        })) {
      kept.append(entry).push_back(L'\0');
    }
    next = std::next(next, static_cast<std::ptrdiff_t>(entry.size() + 1));
  }
  if (kept.empty()) {
    kept.push_back(L'\0');  // An empty block ends in two.
  }
  kept.push_back(L'\0');
  return kept;
}

Result<HelperProcess> HelperProcess::Start(const HelperStart& start) {
  // Before the helper runs: it could otherwise act on this process in between.
  if (const Result<void> shielded = ShieldThisProcess(); !shielded) {
    return std::unexpected(shielded.error());
  }
  Result<wil::unique_handle> job = MakeJob(start.most_memory);
  if (!job) {
    return std::unexpected(job.error());
  }
  Result<Pipe> requests = MakePipe(start.request_pipe);
  if (!requests) {
    return std::unexpected(requests.error());
  }
  Result<Pipe> replies = MakePipe(start.reply_pipe);
  if (!replies) {
    return std::unexpected(replies.error());
  }
  // A write takes what fits and returns: a helper that stops reading cannot hold a worker.
  DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
  if (SetNamedPipeHandleState(requests->write.get(), &mode, nullptr, nullptr) == FALSE) {
    return Failed(L"SetNamedPipeHandleState");
  }
  Result<wil::unique_process_information> created =
      Create(start, requests->read.get(), replies->write.get());
  if (!created) {
    return std::unexpected(created.error());
  }
  HelperProcess helper;
  helper.job_ = *std::move(job);
  helper.process_.reset(std::exchange(created->hProcess, nullptr));
  if (AssignProcessToJobObject(helper.job_.get(), helper.process_.get()) == FALSE) {
    std::unexpected<Error> failed = Failed(L"AssignProcessToJobObject");
    // Suspended and in no job: nothing else would end it.
    static_cast<void>(TerminateProcess(helper.process_.get(), 1));
    return failed;
  }
  // From here on the job ends the process on every way out. The helper's own ends close here with
  // `requests` and `replies`, so a pipe breaks when the helper ends.
  helper.requests_ = std::move(requests->write);
  helper.replies_ = std::move(replies->read);
  if (ResumeThread(created->hThread) == std::bit_cast<DWORD>(-1)) {
    return Failed(L"ResumeThread");
  }
  return helper;
}

Result<std::uint64_t> HelperProcess::Give(HANDLE handle, DWORD access) const {
  HANDLE given = nullptr;  // The helper owns it.
  if (DuplicateHandle(GetCurrentProcess(), handle, process_.get(), &given, access, FALSE, 0) ==
      FALSE) {
    return Failed(L"DuplicateHandle");
  }
  return std::bit_cast<std::uintptr_t>(given);
}

void HelperProcess::Terminate() const noexcept {
  static_cast<void>(TerminateJobObject(job_.get(), 1));
}

std::size_t HelperProcess::PeakMemory() const noexcept {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  return QueryInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits,
                                   sizeof(limits), nullptr) == FALSE
             ? 0
             : limits.PeakProcessMemoryUsed;
}

}  // namespace qi::native
