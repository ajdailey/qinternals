// How the program takes what a taken-over helper can do: a child of this executable reads each
// request and answers it wrong, late, partly or not at all, as the request's address says.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "helper_process.h"
#include "helper_start.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/symbol_helper.h"
#include "qi/native/symbol_messages.h"
#include "qi/native/system_info.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "symbol_helper_client.h"

namespace qi::native {
namespace {

using Answer = std::expected<SymbolReply, HelperFailure>;

constexpr std::chrono::milliseconds kBound{60000};
constexpr const wchar_t* kMockName = L"mock";

// What the child does with a request, sent as its address.
enum class Act : std::uint8_t {
  kAnswer,
  kOtherId,       // A reply to another request.
  kByteAfter,     // A whole reply and one byte more.
  kGarbage,       // No message.
  kCutAndEnd,     // A reply without its last byte, then its end.
  kLateByte,      // A whole reply, and one byte once that was read.
  kNothing,       // No reply, for good.
  kMovePosition,  // Moves the image handle's file position, then a reply.
  kStartProcess,  // Starts this executable; the reply names the failure.
  kTakeMemory,    // Commits memory until Windows refuses.
};

// --- The child. ---

[[nodiscard]] HANDLE HandleOf(std::uint64_t value) noexcept {
  return std::bit_cast<HANDLE>(static_cast<std::uintptr_t>(value));
}

[[nodiscard]] bool ReadAll(std::span<std::byte> into) {
  while (!into.empty()) {
    DWORD read = 0;
    if (ReadFile(GetStdHandle(STD_INPUT_HANDLE), into.data(), static_cast<DWORD>(into.size()),
                 &read, nullptr) == FALSE ||
        read == 0) {
      return false;
    }
    into = into.subspan(read);
  }
  return true;
}

void WriteAll(std::span<const std::byte> bytes) {
  DWORD written = 0;
  static_cast<void>(WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data(),
                              static_cast<DWORD>(bytes.size()), &written, nullptr));
}

[[nodiscard]] std::optional<SymbolRequest> ReadRequest() {
  std::array<std::byte, kMessageHeaderBytes> head{};
  if (!ReadAll(head)) {
    return std::nullopt;
  }
  const std::optional<MessageHeader> header = ParseMessageHeader(head, MessageKind::kRequest);
  if (!header) {
    return std::nullopt;
  }
  std::vector<std::byte> body(header->body);
  return ReadAll(body) ? ParseRequestBody(header->id, body) : std::nullopt;
}

// The request's PDB folder is the value of the test's own event in the child.
void SignalTest(const SymbolRequest& request) {
  static_cast<void>(SetEvent(HandleOf(std::stoull(request.pdb_folder))));
}

[[nodiscard]] SymbolReply StartProcess() {
  const std::wstring program = ExecutablePath().value_or(std::wstring());
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  wil::unique_process_information started;
  if (CreateProcessW(program.c_str(), nullptr, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                     nullptr, &startup, &started) == FALSE) {
    const DWORD error = GetLastError();
    return SymbolFailure{.error = Error::Win32(error, L"CreateProcessW")};
  }
  static_cast<void>(TerminateProcess(started.hProcess, 1));
  return FoundSymbol{.name = L"a second process"};
}

// Ends the process: with the helper's exit code once a commit fails, else with 0.
[[noreturn]] void TakeMemory() {
  constexpr std::size_t kStep = std::size_t{16} << 20U;
  constexpr int kSteps = 256;  // 4 GiB, past the limit a test sets.
  for (int i = 0; i < kSteps; ++i) {
    if (VirtualAlloc(nullptr, kStep, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == nullptr) {
      ExitProcess(static_cast<UINT>(kHelperNoMemoryExitCode));
    }
  }
  ExitProcess(0);
}

void Play(const SymbolRequest& request) {
  std::vector<std::byte> bytes = EncodeReply(request.id, FoundSymbol{.name = kMockName});
  const auto send = [&request](std::span<const std::byte> reply) {
    WriteAll(reply);
    static_cast<void>(SetEvent(HandleOf(request.replied)));
  };
  switch (static_cast<Act>(request.rva)) {
    case Act::kAnswer:
      send(bytes);
      break;
    case Act::kOtherId:
      send(EncodeReply(request.id + 1, FoundSymbol{.name = kMockName}));
      break;
    case Act::kByteAfter:
      bytes.push_back(std::byte{0});
      send(bytes);
      break;
    case Act::kGarbage:
      send(std::vector<std::byte>(kMessageHeaderBytes, std::byte{1}));
      break;
    case Act::kCutAndEnd:
      bytes.pop_back();
      WriteAll(bytes);
      ExitProcess(0);
    case Act::kLateByte:
      send(bytes);
      static_cast<void>(FlushFileBuffers(GetStdHandle(STD_OUTPUT_HANDLE)));  // Until it is read.
      WriteAll(std::array{std::byte{0}});
      SignalTest(request);
      break;
    case Act::kNothing:
      SignalTest(request);
      break;
    case Act::kMovePosition: {
      constexpr LARGE_INTEGER kElsewhere{.QuadPart = 7};
      static_cast<void>(SetFilePointerEx(HandleOf(request.image), kElsewhere, nullptr, FILE_BEGIN));
      send(bytes);
      break;
    }
    case Act::kStartProcess:
      send(EncodeReply(request.id, StartProcess()));
      break;
    case Act::kTakeMemory:
      TakeMemory();
  }
}

// Ends without returning to GoogleTest, whose summary would go to the reply pipe.
TEST(SymbolHelperReplyTest, DISABLED_Child) {
  while (const std::optional<SymbolRequest> request = ReadRequest()) {
    Play(*request);
  }
  ExitProcess(0);
}

// --- The program. ---

struct Child {
  wil::unique_event_nothrow signal;  // Set by SignalTest.
  std::wstring signal_there;         // Its value in the child.
  wil::unique_handle process;
  std::unique_ptr<SymbolHelper> helper;
};

[[nodiscard]] Result<Child> StartChild(std::size_t most_memory = SymbolHelper::kMostMemory) {
  const std::wstring arguments =
      test_support::DisabledTestArguments(L"SymbolHelperReplyTest", L"Child") + L" --gtest_brief=1";
  HelperStart start = RealHelper();
  start.arguments = arguments;
  start.most_memory = most_memory;
  Result<HelperProcess> process = HelperProcess::Start(start);
  if (!process) {
    return std::unexpected(process.error());
  }
  Child child;
  child.signal.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!child.signal ||
      DuplicateHandle(GetCurrentProcess(), process->process(), GetCurrentProcess(),
                      child.process.put(), PROCESS_TERMINATE | SYNCHRONIZE, FALSE, 0) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"test child"));
  }
  const Result<std::uint64_t> given = process->Give(child.signal.get(), EVENT_MODIFY_STATE);
  if (!given) {
    return std::unexpected(given.error());
  }
  child.signal_there = std::to_wstring(*given);
  Result<std::unique_ptr<SymbolHelper>> helper = MakeSymbolHelper(*std::move(process));
  if (!helper) {
    return std::unexpected(helper.error());
  }
  child.helper = *std::move(helper);
  return child;
}

[[nodiscard]] bool Arrived(HANDLE signal) {
  return WaitForSingleObject(signal, static_cast<DWORD>(kBound.count())) == WAIT_OBJECT_0;
}

[[nodiscard]] Result<SymbolImage> OwnImage() {
  return ExecutablePath().and_then(
      [](const std::wstring& path) { return SymbolImage::Open(path); });
}

[[nodiscard]] Answer Ask(const Child& child, const SymbolImage& image, Act act,
                         std::chrono::milliseconds bound = kBound) {
  return child.helper->Ask(
      {.image = &image, .rva = static_cast<std::uint32_t>(act), .pdb_folder = child.signal_there},
      bound);
}

// How a new child that does `act` ended; nullopt after a reply.
[[nodiscard]] std::optional<HelperEnd> EndAfter(
    Act act, std::chrono::milliseconds bound = kBound,
    std::size_t most_memory = SymbolHelper::kMostMemory) {
  const Result<Child> child = StartChild(most_memory);
  const Result<SymbolImage> image = OwnImage();
  if (!child || !image) {
    ADD_FAILURE() << (child ? image.error() : child.error()).ToString();
    return std::nullopt;
  }
  const Answer answer = Ask(*child, *image, act, bound);
  if (answer) {
    return std::nullopt;
  }
  EXPECT_TRUE(Arrived(child->process.get())) << "still running";
  return answer.error().end;
}

// The control: the child's protocol works, so a refusal below is for what it did wrong.
TEST(SymbolHelperReplyTest, AWholeReplyIsTaken) {
  const Result<Child> child = StartChild();
  ASSERT_TRUE(child) << child.error().ToString();
  const Result<SymbolImage> image = OwnImage();
  ASSERT_TRUE(image) << image.error().ToString();
  for (int round = 0; round < 2; ++round) {
    const Answer answer = Ask(*child, *image, Act::kAnswer);
    ASSERT_TRUE(answer) << answer.error().error.ToString();
    const auto* found = std::get_if<FoundSymbol>(&*answer);
    ASSERT_TRUE(found);
    EXPECT_EQ(found->name, kMockName);
  }
}

TEST(SymbolHelperReplyTest, AWrongReplyIsBroken) {
  EXPECT_EQ(EndAfter(Act::kOtherId), HelperEnd::kBrokenReply);
  EXPECT_EQ(EndAfter(Act::kByteAfter), HelperEnd::kBrokenReply);
  EXPECT_EQ(EndAfter(Act::kGarbage), HelperEnd::kBrokenReply);
}

TEST(SymbolHelperReplyTest, ACutReplyAndExitCode0IsAnEnd) {
  EXPECT_EQ(EndAfter(Act::kCutAndEnd), HelperEnd::kEnded);
}

TEST(SymbolHelperReplyTest, NoReplyIsATimeout) {
  constexpr std::chrono::milliseconds kShort{200};
  EXPECT_EQ(EndAfter(Act::kNothing, kShort), HelperEnd::kTimedOut);
}

TEST(SymbolHelperReplyTest, TheMemoryLimitHolds) {
  constexpr std::size_t kLimit = std::size_t{1} << 30U;
  EXPECT_EQ(EndAfter(Act::kTakeMemory, kBound, kLimit), HelperEnd::kNoMemory);
}

// The next request was not read, so its file is not to blame.
TEST(SymbolHelperReplyTest, AByteAfterATakenReplyFailsTheNextRequestUnread) {
  const Result<Child> child = StartChild();
  ASSERT_TRUE(child) << child.error().ToString();
  const Result<SymbolImage> image = OwnImage();
  ASSERT_TRUE(image) << image.error().ToString();
  ASSERT_TRUE(Ask(*child, *image, Act::kLateByte));
  ASSERT_TRUE(Arrived(child->signal.get()));
  const Answer next = Ask(*child, *image, Act::kAnswer);
  ASSERT_FALSE(next);
  EXPECT_EQ(next.error().end, HelperEnd::kNoRequest);
}

TEST(SymbolHelperReplyTest, AHelperEndedWhileIdleFailsTheNextRequestUnread) {
  const Result<Child> child = StartChild();
  ASSERT_TRUE(child) << child.error().ToString();
  const Result<SymbolImage> image = OwnImage();
  ASSERT_TRUE(image) << image.error().ToString();
  ASSERT_TRUE(Ask(*child, *image, Act::kAnswer));
  ASSERT_NE(TerminateProcess(child->process.get(), 1), FALSE);
  ASSERT_TRUE(Arrived(child->process.get()));
  const Answer next = Ask(*child, *image, Act::kAnswer);
  ASSERT_FALSE(next);
  EXPECT_EQ(next.error().end, HelperEnd::kNoRequest);
}

TEST(SymbolHelperReplyTest, StopOnAnotherThreadEndsAWaitingLookup) {
  const Result<Child> child = StartChild();
  ASSERT_TRUE(child) << child.error().ToString();
  const Result<SymbolImage> image = OwnImage();
  ASSERT_TRUE(image) << image.error().ToString();
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  static_cast<void>(
      workers.Submit(workers::Pool::kIo, L"stop", [&child](const std::stop_token& /*stop*/) {
        EXPECT_TRUE(Arrived(child->signal.get()));  // The child has the request.
        child->helper->Stop();
      }));
  const Answer answer = Ask(*child, *image, Act::kNothing);
  ASSERT_FALSE(answer);
  EXPECT_EQ(answer.error().end, HelperEnd::kEnded);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST(SymbolHelperReplyTest, TheHelperHasAFileObjectOfItsOwn) {
  const Result<Child> child = StartChild();
  ASSERT_TRUE(child) << child.error().ToString();
  const Result<SymbolImage> image = OwnImage();
  ASSERT_TRUE(image) << image.error().ToString();
  constexpr LARGE_INTEGER kStart{.QuadPart = 0};
  ASSERT_NE(SetFilePointerEx(image->handle(), kStart, nullptr, FILE_BEGIN), FALSE);
  ASSERT_TRUE(Ask(*child, *image, Act::kMovePosition));
  LARGE_INTEGER position{};
  ASSERT_NE(SetFilePointerEx(image->handle(), kStart, &position, FILE_CURRENT), FALSE);
  EXPECT_EQ(position.QuadPart, 0) << "the helper moved the program's file position";
}

TEST(SymbolHelperReplyTest, AHelperStartsNoProcess) {
  const Result<Child> child = StartChild();
  ASSERT_TRUE(child) << child.error().ToString();
  const Result<SymbolImage> image = OwnImage();
  ASSERT_TRUE(image) << image.error().ToString();
  const Answer answer = Ask(*child, *image, Act::kStartProcess);
  ASSERT_TRUE(answer) << answer.error().error.ToString();
  EXPECT_TRUE(std::holds_alternative<SymbolFailure>(*answer)) << "a second process";
}

}  // namespace
}  // namespace qi::native
