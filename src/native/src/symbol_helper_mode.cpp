#include "symbol_helper_mode.h"

#include <wil/resource.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "low_token.h"
#include "qi/native/kits_feedback.h"
#include "qi/native/loader_rules.h"
#include "qi/native/symbol_helper.h"
#include "qi/native/symbol_messages.h"
#include "qi/native/system_info.h"
#include "symbol_session.h"

namespace qi::native {
namespace {

enum class Got : std::uint8_t { kAll, kEnd, kCut };

// Fills `into` from the pipe: kEnd when the pipe closed before the first byte.
[[nodiscard]] Got ReadAll(HANDLE pipe, std::span<std::byte> into) noexcept {
  bool any = false;
  while (!into.empty()) {
    DWORD read = 0;
    if (ReadFile(pipe, into.data(), static_cast<DWORD>(into.size()), &read, nullptr) == FALSE ||
        read == 0) {
      return any ? Got::kCut : Got::kEnd;
    }
    any = true;
    into = into.subspan(read);
  }
  return Got::kAll;
}

[[nodiscard]] bool WriteAll(HANDLE pipe, std::span<const std::byte> bytes) noexcept {
  while (!bytes.empty()) {
    DWORD written = 0;
    if (WriteFile(pipe, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ==
        FALSE) {
      return false;
    }
    bytes = bytes.subspan(written);
  }
  return true;
}

// The value of a handle this process owns.
[[nodiscard]] HANDLE HandleOf(std::uint64_t value) noexcept {
  return std::bit_cast<HANDLE>(static_cast<std::uintptr_t>(value));
}

[[nodiscard]] Result<SymbolSession> OpenSession() {
  const Result<std::wstring> folder = ExecutableFolder();
  if (!folder) {
    return std::unexpected(folder.error());
  }
  return SymbolSession::Open(*folder, QueryKitsFeedback());
}

[[nodiscard]] bool OutOfMemory(const Error& error) noexcept {
  return error.kind() == ErrorKind::kWin32 &&
         (error.code() == ERROR_NOT_ENOUGH_MEMORY || error.code() == ERROR_OUTOFMEMORY ||
          error.code() == ERROR_COMMITMENT_LIMIT);
}

// Thrown as std::bad_alloc is: the program that asked learns it from the exit code.
void ThrowWhenOutOfMemory(const Error& error) {
  if (OutOfMemory(error)) {
    throw std::bad_alloc();
  }
}

[[nodiscard]] SymbolReply Answer(std::optional<SymbolSession>& session,
                                 const SymbolRequest& request) {
  const wil::unique_hfile image(HandleOf(request.image));
  if (!session) {
    Result<SymbolSession> opened = OpenSession();
    if (!opened) {
      ThrowWhenOutOfMemory(opened.error());
      return SymbolFailure{.no_session = true, .error = std::move(opened.error())};
    }
    session = *std::move(opened);
  }
  Result<FoundSymbol> found =
      session->Find(image.get(), request.image_path, request.rva, request.pdb_folder);
  if (!found) {
    ThrowWhenOutOfMemory(found.error());
    return SymbolFailure{.error = std::move(found.error())};
  }
  return *std::move(found);
}

[[nodiscard]] int Serve(const HelperPipes& pipes) {
  std::optional<SymbolSession> session;
  for (;;) {
    std::array<std::byte, kMessageHeaderBytes> head{};
    if (const Got got = ReadAll(pipes.requests, head); got != Got::kAll) {
      return got == Got::kEnd ? 0 : kHelperBadRequestExitCode;
    }
    const std::optional<MessageHeader> header = ParseMessageHeader(head, MessageKind::kRequest);
    if (!header) {
      return kHelperBadRequestExitCode;
    }
    std::vector<std::byte> body(header->body);
    if (ReadAll(pipes.requests, body) != Got::kAll) {
      return kHelperBadRequestExitCode;
    }
    const std::optional<SymbolRequest> request = ParseRequestBody(header->id, body);
    if (!request) {
      return kHelperBadRequestExitCode;
    }
    if (!WriteAll(pipes.replies, EncodeReply(request->id, Answer(session, *request)))) {
      return 0;  // The program that asked is gone.
    }
    static_cast<void>(SetEvent(HandleOf(request->replied)));
  }
}

// Whether this process has the rights of a helper: the DLLs never run with more.
[[nodiscard]] bool HasLowRights() {
  const Result<DWORD> integrity =
      OpenOwnToken(TOKEN_QUERY).and_then([](const wil::unique_handle& token) {
        return IntegrityOf(token.get());
      });
  return integrity && *integrity <= DWORD{SECURITY_MANDATORY_LOW_RID};
}

}  // namespace

bool AsksForSymbolHelper(std::wstring_view command_line) noexcept {
  // The program's name ends at the next quote when it starts with one, else at a space.
  const bool quoted = command_line.starts_with(L'"');
  const std::size_t end = command_line.find(quoted ? L'"' : L' ', 1);
  if (end == std::wstring_view::npos) {
    return false;
  }
  std::wstring_view rest = command_line.substr(end + 1);
  constexpr std::wstring_view kSpaces = L" \t";
  const std::size_t first = rest.find_first_not_of(kSpaces);
  if (first == std::wstring_view::npos) {
    return false;
  }
  rest = rest.substr(first, rest.find_last_not_of(kSpaces) + 1 - first);
  return rest == kSymbolHelperArgument;
}

int ServeSymbolRequests(const HelperPipes& pipes) {
  try {
    return Serve(pipes);
  } catch (const std::bad_alloc&) {
    return kHelperNoMemoryExitCode;
  }
}

std::optional<int> RunSymbolHelperWhenAsked() {
  if (!AsksForSymbolHelper(GetCommandLineW())) {
    return std::nullopt;
  }
  if (!ApplyLoaderRules()) {
    return kHelperUsageExitCode;
  }
  // The program that starts the helper sets the job's crash rule too; either one keeps a crash
  // without a window.
  static_cast<void>(
      SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX));
  // Not owned: the process's standard handles.
  const HelperPipes pipes{.requests = GetStdHandle(STD_INPUT_HANDLE),
                          .replies = GetStdHandle(STD_OUTPUT_HANDLE)};
  if (GetFileType(pipes.requests) != FILE_TYPE_PIPE ||
      GetFileType(pipes.replies) != FILE_TYPE_PIPE || !HasLowRights()) {
    return kHelperUsageExitCode;
  }
  return ServeSymbolRequests(pipes);
}

}  // namespace qi::native
