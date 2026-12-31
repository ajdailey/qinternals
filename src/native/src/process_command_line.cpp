#include "qi/native/process_command_line.h"

#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "nt/ntdll.h"
#include "nt/query_buffer.h"
#include "qi/common/error.h"

namespace qi::native {
namespace {

constexpr const wchar_t* kOperation = L"NtQueryInformationProcess(ProcessCommandLineInformation)";
constexpr std::size_t kFirstBuffer = 4096;
constexpr NTSTATUS kNotMade = -1;  // Any failure: the call's own error replaces it.

}  // namespace

Result<std::wstring> QueryCommandLine(const ProcessHandle& process, const SystemCalls& calls) {
  const nt::NtQueryInformationProcessFn query = nt::Ntdll().query_information_process;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(ERROR_NOT_SUPPORTED, kOperation));
  }
  std::optional<Error> refused;
  const Result<std::vector<std::byte>> buffer = nt::QueryGrowing(
      kFirstBuffer, kOperation, [query, &process, &calls, &refused](void* data, std::size_t size) {
        ULONG needed = 0;
        NTSTATUS status = kNotMade;
        if (Result<void> made = calls.Run([&] {
              status = query(process.get(), nt::kProcessCommandLineInformation, data,
                             static_cast<ULONG>(size), &needed);
            });
            !made) {
          refused = made.error();
        }
        return nt::QueryStatus{.status = status, .needed = needed};
      });
  if (refused) {
    return std::unexpected(*std::move(refused));
  }
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  const std::optional<UNICODE_STRING> text = nt::ReadAt<UNICODE_STRING>(*buffer, 0);
  std::optional<std::wstring> command_line =
      text ? nt::StringInBuffer(*buffer, *text) : std::nullopt;
  if (!command_line) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, kOperation));
  }
  return *std::move(command_line);
}

}  // namespace qi::native
