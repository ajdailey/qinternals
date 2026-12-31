#include "qi/native/symbol_helper.h"

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bounded_open.h"
#include "helper_process.h"
#include "qi/native/performance_clock.h"
#include "qi/native/system_info.h"
#include "symbol_helper_client.h"
#include "symbol_helper_mode.h"

namespace qi::native {
namespace {

// How long a full request pipe is left alone before the next write.
constexpr DWORD kFullPipeMilliseconds = 2;
// The event is the helper's to set, so the pipe is looked at without it too.
constexpr std::chrono::milliseconds kLook{250};

[[nodiscard]] DWORD Milliseconds(std::chrono::milliseconds time) noexcept {
  return static_cast<DWORD>(std::max<std::chrono::milliseconds::rep>(time.count(), 0));
}

class HelperClient final : public SymbolHelper {
 public:
  HelperClient(HelperProcess process, wil::unique_event_nothrow replied,
               std::uint64_t given_event) noexcept
      : process_(std::move(process)), replied_(std::move(replied)), given_event_(given_event) {}

  [[nodiscard]] std::expected<SymbolReply, HelperFailure> Ask(
      const SymbolLookup& lookup, std::chrono::milliseconds bound) override {
    const std::wstring folder = FolderOf(lookup.image->path());
    for (const std::wstring_view searched : {std::wstring_view(folder), lookup.pdb_folder}) {
      if (searched.contains(L';')) {
        return SymbolFailure{
            .error = Error::Win32(ERROR_BAD_PATHNAME,
                                  std::format(L"{}: ';' separates symbol search paths", searched))};
      }
    }
    std::expected<SymbolReply, HelperFailure> reply = AskOnce(lookup, AwakeNow() + bound);
    if (!reply) {
      process_.Terminate();
    }
    return reply;
  }

  void Stop() noexcept override { process_.Terminate(); }

 private:
  [[nodiscard]] std::expected<SymbolReply, HelperFailure> AskOnce(const SymbolLookup& lookup,
                                                                  AwakeTime deadline) {
    received_.clear();
    if (const std::expected<void, HelperFailure> quiet = Receive(); !quiet) {
      return NotAsked(quiet.error().error);
    }
    if (!received_.empty()) {
      return NotAsked(Error::Win32(ERROR_INVALID_DATA, L"symbol helper: a reply nobody asked for"));
    }
    replied_.ResetEvent();
    // A file object of the helper's own: a call the helper blocks in there cannot hold a handle of
    // this process. Its copy here closes before the helper learns of it.
    Result<wil::unique_hfile> file =
        detail::OpenAgain(lookup.image->handle(), lookup.image->path(),
                          {.access = FILE_GENERIC_READ,
                           .share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           .options = nt::kFileNonDirectoryFile});
    if (!file) {
      return SymbolFailure{.error = file.error()};
    }
    const Result<std::uint64_t> image = process_.Give(file->get(), FILE_GENERIC_READ);
    if (!image) {
      return NotAsked(HasEnded() ? Ended().error : image.error());
    }
    file->reset();
    const std::uint32_t id = ++last_id_;
    const Result<std::vector<std::byte>> request =
        EncodeRequest({.id = id,
                       .rva = lookup.rva,
                       .image = *image,
                       .replied = given_event_,
                       .image_path = lookup.image->path(),
                       .pdb_folder = std::wstring(lookup.pdb_folder)});
    if (!request) {
      return NotAsked(request.error());
    }
    if (const Result<void> sent = Send(*request, deadline); !sent) {
      return NotAsked(sent.error());
    }
    return ReadReply(id, deadline);
  }

  [[nodiscard]] Result<void> Send(std::span<const std::byte> bytes, AwakeTime deadline) {
    std::size_t part = bytes.size();
    while (!bytes.empty()) {
      part = std::min(part, bytes.size());
      DWORD written = 0;
      if (WriteFile(process_.requests(), bytes.data(), static_cast<DWORD>(part), &written,
                    nullptr) == FALSE) {
        const DWORD error = GetLastError();
        return std::unexpected(HasEnded() ? Ended().error : Error::Win32(error, L"WriteFile"));
      }
      bytes = bytes.subspan(written);
      if (written != 0) {
        continue;
      }
      // What does not fit whole may not be taken at all: try less.
      part = std::max<std::size_t>(part / 2, 1);
      if (WaitForSingleObject(process_.process(), kFullPipeMilliseconds) == WAIT_OBJECT_0) {
        return std::unexpected(Ended().error);
      }
      if (AwakeNow() >= deadline) {
        return std::unexpected(TimedOut().error);
      }
    }
    return {};
  }

  [[nodiscard]] std::expected<SymbolReply, HelperFailure> ReadReply(std::uint32_t id,
                                                                    AwakeTime deadline) {
    const std::array<HANDLE, 2> signals{replied_.get(), process_.process()};
    for (bool ended = false;;) {
      if (const std::expected<void, HelperFailure> read = Receive(); !read) {
        return std::unexpected(read.error());
      }
      if (received_.size() >= kMessageHeaderBytes) {
        const std::optional<MessageHeader> header = ParseMessageHeader(
            std::span(received_).first<kMessageHeaderBytes>(), MessageKind::kReply);
        const std::span<const std::byte> body = std::span(received_).subspan(kMessageHeaderBytes);
        if (!header || header->id != id || body.size() > header->body) {
          return Broken();
        }
        if (body.size() == header->body) {
          std::optional<SymbolReply> reply = ParseReplyBody(body);
          return reply ? std::expected<SymbolReply, HelperFailure>(*std::move(reply)) : Broken();
        }
      }
      // The end was seen before the read above, which so took all the helper wrote.
      if (ended) {
        return std::unexpected(Ended());
      }
      const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - AwakeNow());
      if (left.count() <= 0) {
        return std::unexpected(TimedOut());
      }
      const DWORD signal =
          WaitForMultipleObjects(static_cast<DWORD>(signals.size()), signals.data(), FALSE,
                                 Milliseconds(std::min(left, kLook)));
      ended = signal == WAIT_OBJECT_0 + 1;
      if (signal == WAIT_FAILED) {
        const DWORD error = GetLastError();
        return NotAsked(Error::Win32(error, L"WaitForMultipleObjects"));
      }
    }
  }

  // Takes what the reply pipe holds into received_, without waiting, up to one byte past the
  // largest message.
  [[nodiscard]] std::expected<void, HelperFailure> Receive() {
    constexpr std::size_t kMost = kMessageHeaderBytes + kMostReplyBody + 1;
    DWORD available = 0;
    if (PeekNamedPipe(process_.replies(), nullptr, 0, nullptr, &available, nullptr) == FALSE) {
      return {};  // Broken and empty: the process's end tells.
    }
    const std::size_t had = received_.size();
    const std::size_t size = std::min<std::size_t>(available, kMost - had);
    if (size == 0) {
      return {};
    }
    received_.resize(had + size);
    DWORD read = 0;
    if (ReadFile(process_.replies(), std::span(received_).subspan(had).data(),
                 static_cast<DWORD>(size), &read, nullptr) == FALSE) {
      const DWORD error = GetLastError();
      return std::unexpected(
          HelperFailure{.end = HelperEnd::kBrokenReply, .error = Error::Win32(error, L"ReadFile")});
    }
    received_.resize(had + read);
    return {};
  }

  [[nodiscard]] bool HasEnded() const noexcept {
    return WaitForSingleObject(process_.process(), 0) == WAIT_OBJECT_0;
  }

  // The failure of a process that has ended. Its exit code is the helper's word, for the log.
  [[nodiscard]] HelperFailure Ended() const {
    constexpr std::size_t kMib = std::size_t{1} << 20U;
    DWORD code = 0;
    static_cast<void>(GetExitCodeProcess(process_.process(), &code));
    const bool memory = code == DWORD{kHelperNoMemoryExitCode};
    return {.end = memory ? HelperEnd::kNoMemory : HelperEnd::kEnded,
            .error = Error::Win32(
                memory ? ERROR_NOT_ENOUGH_MEMORY : ERROR_PROCESS_ABORTED,
                std::format(L"symbol helper ended with exit code 0x{:X}, {} MiB at most", code,
                            process_.PeakMemory() / kMib))};
  }
  [[nodiscard]] static std::unexpected<HelperFailure> NotAsked(Error error) {
    return std::unexpected(HelperFailure{.end = HelperEnd::kNoRequest, .error = std::move(error)});
  }
  [[nodiscard]] static HelperFailure TimedOut() {
    return {.end = HelperEnd::kTimedOut,
            .error = Error::Win32(ERROR_TIMEOUT, L"symbol helper: no reply in time")};
  }
  [[nodiscard]] static std::unexpected<HelperFailure> Broken() {
    return std::unexpected(
        HelperFailure{.end = HelperEnd::kBrokenReply,
                      .error = Error::Win32(ERROR_INVALID_DATA, L"symbol helper: broken reply")});
  }

  HelperProcess process_;
  wil::unique_event_nothrow replied_;
  std::uint64_t given_event_;
  std::uint32_t last_id_ = 0;
  std::vector<std::byte> received_;
};

}  // namespace

Result<std::unique_ptr<SymbolHelper>> MakeSymbolHelper(HelperProcess process) {
  wil::unique_event_nothrow replied(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!replied) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"CreateEventW"));
  }
  const Result<std::uint64_t> given = process.Give(replied.get(), EVENT_MODIFY_STATE);
  if (!given) {
    return std::unexpected(given.error());
  }
  return std::make_unique<HelperClient>(std::move(process), std::move(replied), *given);
}

Result<std::unique_ptr<SymbolHelper>> SymbolHelper::Start(HelperProgram program) {
  return HelperProcess::Start({.arguments = kSymbolHelperArgument,
                               .most_memory = kMostMemory,
                               .request_pipe = kMessageHeaderBytes + kMostRequestBody,
                               .reply_pipe = kMessageHeaderBytes + kMostReplyBody,
                               .window_calls = program == HelperProgram::kWindows
                                                   ? WindowCalls::kAllowed
                                                   : WindowCalls::kRefused})
      .and_then(&MakeSymbolHelper);
}

}  // namespace qi::native
