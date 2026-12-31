// The messages between a program and its symbol helper: what each side writes the other reads, and
// a message that is cut, too long or out of range is refused. The seeds of both fuzz targets replay
// here.

#include "qi/native/symbol_messages.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/visible_text.h"

namespace qi::native::fuzz {
int SymbolRequestOneInput(const std::uint8_t* data, std::size_t size);
int SymbolReplyOneInput(const std::uint8_t* data, std::size_t size);
}  // namespace qi::native::fuzz

namespace qi::native {
namespace {

using Bytes = std::vector<std::byte>;

constexpr std::uint32_t kId = 7;
constexpr std::uint32_t kReplyId = 9;
constexpr std::uint32_t kRva = 0x1234;
constexpr std::uint64_t kImage = 0x1C4;
constexpr std::uint64_t kReplied = 0x1C8;
constexpr std::uint64_t kOffset = 0x10;
constexpr std::uint32_t kCode = 487;

constexpr std::size_t kVersionAt = 4;
constexpr std::size_t kKindAt = 6;
constexpr std::size_t kBodySizeAt = 12;

[[nodiscard]] SymbolRequest MockRequest() {
  return {.id = kId,
          .rva = kRva,
          .image = kImage,
          .replied = kReplied,
          .image_path = L"C:\\mock\\mock.dll",
          .pdb_folder = L"C:\\cache\\mock.pdb\\1"};
}

[[nodiscard]] FoundSymbol MockFound() {
  return {.name = L"mock::Function",
          .offset = kOffset,
          .source = SymbolSource::kPdb,
          .pdb = L"C:\\mock\\mock.pdb"};
}

[[nodiscard]] std::optional<MessageHeader> HeaderOf(const Bytes& message, MessageKind kind) {
  return ParseMessageHeader(std::span(message).first<kMessageHeaderBytes>(), kind);
}
[[nodiscard]] std::span<const std::byte> BodyOf(const Bytes& message) {
  return std::span(message).subspan(kMessageHeaderBytes);
}
// The value of `message` with the 32 bits at `at` of its body replaced.
[[nodiscard]] Bytes WithBodyValue(Bytes message, std::size_t at, std::uint32_t value) {
  constexpr unsigned kByteBits = 8;
  for (std::size_t i = 0; i < sizeof(value); ++i) {
    message.at(kMessageHeaderBytes + at + i) = static_cast<std::byte>(value >> (i * kByteBits));
  }
  return message;
}

TEST(SymbolMessagesTest, ARequestReadsAsWritten) {
  const Result<Bytes> message = EncodeRequest(MockRequest());
  ASSERT_TRUE(message) << message.error().ToString();
  const MessageHeader header = HeaderOf(*message, MessageKind::kRequest).value_or(MessageHeader{});
  EXPECT_EQ(header.id, kId);
  EXPECT_EQ(header.body, message->size() - kMessageHeaderBytes);
  EXPECT_EQ(ParseRequestBody(header.id, BodyOf(*message)), MockRequest());
}

TEST(SymbolMessagesTest, ARequestOutOfRangeIsNeitherWrittenNorRead) {
  constexpr std::size_t kBad = 5;
  std::vector<SymbolRequest> bad(kBad, MockRequest());
  bad.at(0).image = 0;
  bad.at(1).replied = 0;
  bad.at(2).image_path.clear();
  bad.at(3).image_path.assign(kMostPathUnits + 1, L'a');
  bad.at(4).pdb_folder.push_back(L'\0');
  for (const SymbolRequest& request : bad) {
    EXPECT_FALSE(EncodeRequest(request));
  }
  // A NUL in the image path: the first unit after the two lengths.
  const Result<Bytes> message = EncodeRequest(MockRequest());
  ASSERT_TRUE(message);
  constexpr std::size_t kPathAt = 28;
  EXPECT_FALSE(ParseRequestBody(kId, BodyOf(WithBodyValue(*message, kPathAt, 0))));
  // No image handle.
  EXPECT_FALSE(ParseRequestBody(kId, BodyOf(WithBodyValue(*message, sizeof(std::uint32_t), 0))));
}

TEST(SymbolMessagesTest, AReplyReadsAsWritten) {
  const std::vector<SymbolReply> replies{
      MockFound(), FoundSymbol{.name = L"mock", .source = SymbolSource::kExports},
      SymbolFailure{.error = Error::Win32(kCode, L"SymFromAddrW")},
      SymbolFailure{.no_session = true, .error = Error::NtStatus(-1, L"mock")},
      SymbolFailure{.error = Error::HResult(-2, L"")}};
  for (const SymbolReply& reply : replies) {
    const Bytes message = EncodeReply(kReplyId, reply);
    const MessageHeader header = HeaderOf(message, MessageKind::kReply).value_or(MessageHeader{});
    EXPECT_EQ(header.id, kReplyId);
    EXPECT_EQ(header.body, message.size() - kMessageHeaderBytes);
    EXPECT_TRUE(ParseReplyBody(BodyOf(message)) == reply);
  }
}

// Every shorter and every longer body is refused, so a reply cut by a crash is never read.
TEST(SymbolMessagesTest, ABodyOfAnotherSizeIsRefused) {
  const Result<Bytes> request = EncodeRequest(MockRequest());
  ASSERT_TRUE(request);
  Bytes reply = EncodeReply(1, MockFound());
  for (std::size_t size = 0; size < BodyOf(*request).size(); ++size) {
    EXPECT_FALSE(ParseRequestBody(1, BodyOf(*request).first(size))) << size;
  }
  for (std::size_t size = 0; size < BodyOf(reply).size(); ++size) {
    EXPECT_FALSE(ParseReplyBody(BodyOf(reply).first(size))) << size;
  }
  reply.push_back(std::byte{0});
  EXPECT_FALSE(ParseReplyBody(BodyOf(reply)));
}

TEST(SymbolMessagesTest, AHeaderOfAnotherKindVersionOrSizeIsRefused) {
  const Bytes message = EncodeReply(1, MockFound());
  EXPECT_TRUE(HeaderOf(message, MessageKind::kReply));
  EXPECT_FALSE(HeaderOf(message, MessageKind::kRequest));
  for (const std::size_t at : {std::size_t{0}, kVersionAt, kKindAt}) {
    Bytes changed = message;
    changed.at(at) = ~changed.at(at);
    EXPECT_FALSE(HeaderOf(changed, MessageKind::kReply)) << at;
  }
  Bytes large = message;
  large.at(kBodySizeAt + 3) = std::byte{1};
  EXPECT_FALSE(HeaderOf(large, MessageKind::kReply));
}

// A length that names more than the body holds, or more than its limit, and a value of no name.
TEST(SymbolMessagesTest, AReplyOutOfRangeIsRefused) {
  const Bytes message = EncodeReply(1, MockFound());
  constexpr std::size_t kOutcomeAt = 0;
  constexpr std::size_t kSourceAt = 4;
  constexpr std::size_t kNameUnitsAt = 12;
  constexpr std::size_t kPdbUnitsAt = 16;
  constexpr std::uint32_t kLarge = 0xFFFF'FFFF;
  for (const std::size_t at : {kOutcomeAt, kSourceAt, kNameUnitsAt, kPdbUnitsAt}) {
    EXPECT_FALSE(ParseReplyBody(BodyOf(WithBodyValue(message, at, kLarge)))) << at;
    EXPECT_FALSE(ParseReplyBody(BodyOf(WithBodyValue(message, at, 3)))) << at;
  }
  Bytes failure = EncodeReply(1, SymbolFailure{.error = Error::Win32(kCode, L"mock")});
  EXPECT_FALSE(ParseReplyBody(BodyOf(WithBodyValue(failure, kSourceAt, 3))));  // ErrorKind.
}

// The name is the PDB's to choose: a line break or a direction mark does not reach a window.
TEST(SymbolMessagesTest, HiddenCharactersOfAReplyAreMarks) {
  const Bytes found = EncodeReply(
      1, FoundSymbol{.name = L"a\nb\x202E", .source = SymbolSource::kPdb, .pdb = L"C:\\m\x1B.pdb"});
  const std::optional<SymbolReply> reply = ParseReplyBody(BodyOf(found));
  ASSERT_TRUE(reply);
  const std::wstring mark(1, kHiddenMark);
  EXPECT_EQ(std::get<FoundSymbol>(*reply).name, L"a" + mark + L"b" + mark);
  EXPECT_EQ(std::get<FoundSymbol>(*reply).pdb, L"C:\\m" + mark + L".pdb");
  const Bytes failed = EncodeReply(1, SymbolFailure{.error = Error::Win32(1, L"x\r\n")});
  const std::optional<SymbolReply> failure = ParseReplyBody(BodyOf(failed));
  ASSERT_TRUE(failure);
  EXPECT_EQ(std::get<SymbolFailure>(*failure).error.operation(), L"x" + mark + mark);
}

TEST(SymbolMessagesTest, WhatDoesNotFitAReplyIsCutOrAFailure) {
  const auto parsed = [](const SymbolReply& reply) {
    return ParseReplyBody(BodyOf(EncodeReply(1, reply)));
  };
  const auto name = parsed(FoundSymbol{.name = std::wstring(kMostNameUnits + 1, L'n')});
  ASSERT_TRUE(name);
  EXPECT_EQ(std::get<FoundSymbol>(*name).name.size(), kMostNameUnits);
  const auto error =
      parsed(SymbolFailure{.error = Error::Win32(1, std::wstring(kMostErrorUnits + 1, L'e'))});
  ASSERT_TRUE(error);
  EXPECT_EQ(std::get<SymbolFailure>(*error).error.operation().size(), kMostErrorUnits);
  const auto offset = parsed(FoundSymbol{.offset = std::uint64_t{1} << 32U});
  ASSERT_TRUE(offset);
  EXPECT_TRUE(std::holds_alternative<SymbolFailure>(*offset));
  const auto pdb = parsed(FoundSymbol{.pdb = std::wstring(kMostPathUnits + 1, L'p')});
  ASSERT_TRUE(pdb);
  EXPECT_TRUE(std::holds_alternative<SymbolFailure>(*pdb));
}

[[nodiscard]] std::vector<std::uint8_t> ReadSeed(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  return {chars.begin(), chars.end()};
}

// Replays the seeds of `corpus` and returns which of them parse.
[[nodiscard]] std::map<std::string, bool> Replay(const std::filesystem::path& corpus,
                                                 int (*harness)(const std::uint8_t*, std::size_t),
                                                 bool (*parses)(std::span<const std::byte>)) {
  std::map<std::string, bool> seeds;
  for (const auto& entry : std::filesystem::directory_iterator(corpus)) {
    const std::vector<std::uint8_t> seed = ReadSeed(entry.path());
    EXPECT_EQ(harness(seed.data(), seed.size()), 0) << entry.path();
    seeds[entry.path().filename().string()] =
        seed.size() >= kMessageHeaderBytes &&
        parses(std::as_bytes(std::span(seed)).subspan(kMessageHeaderBytes));
  }
  return seeds;
}

TEST(SymbolMessagesTest, ReplaysTheRequestCorpus) {
  const std::map<std::string, bool> expected{
      {"cache_folder.bin", true}, {"no_folder.bin", true}, {"cut.bin", false}};
  EXPECT_EQ(
      Replay(QI_SYMBOL_REQUEST_CORPUS, &fuzz::SymbolRequestOneInput,
             [](std::span<const std::byte> body) { return ParseRequestBody(1, body).has_value(); }),
      expected);
}

TEST(SymbolMessagesTest, ReplaysTheReplyCorpus) {
  const std::map<std::string, bool> expected{{"found.bin", true},
                                             {"failed.bin", true},
                                             {"no_session.bin", true},
                                             {"hidden_text.bin", true},
                                             {"long_name.bin", false}};
  EXPECT_EQ(
      Replay(QI_SYMBOL_REPLY_CORPUS, &fuzz::SymbolReplyOneInput,
             [](std::span<const std::byte> body) { return ParseReplyBody(body).has_value(); }),
      expected);
}

}  // namespace
}  // namespace qi::native
