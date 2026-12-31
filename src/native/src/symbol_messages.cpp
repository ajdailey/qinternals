#include "qi/native/symbol_messages.h"

#include <algorithm>
#include <expected>
#include <limits>
#include <string_view>
#include <utility>

#include "qi/common/visible_text.h"

namespace qi::native {
namespace {

constexpr std::uint32_t kMark = 0x4D53'4951;  // "QISM"
constexpr std::uint32_t kInvalidData = 13;    // ERROR_INVALID_DATA
constexpr unsigned kBitsPerByte = 8;

enum class Outcome : std::uint8_t { kFound, kFailed, kNoSession };

// Appends little-endian values to a message.
class Writer {
 public:
  explicit Writer(std::size_t bytes) { bytes_.reserve(bytes); }

  template <typename Value>
  void Put(Value value) {
    for (std::size_t i = 0; i < sizeof(Value); ++i) {
      bytes_.push_back(
          static_cast<std::byte>(static_cast<std::uint64_t>(value) >> (i * kBitsPerByte)));
    }
  }
  void PutText(std::wstring_view text) {
    for (const wchar_t unit : text) {
      Put(static_cast<std::uint16_t>(unit));
    }
  }
  [[nodiscard]] std::vector<std::byte> Take() noexcept { return std::move(bytes_); }

 private:
  std::vector<std::byte> bytes_;
};

// Reads little-endian values; past the end, or a text past its limit, it fails for good and gives
// zeros.
class Reader {
 public:
  explicit Reader(std::span<const std::byte> bytes) noexcept : rest_(bytes) {}

  template <typename Value>
  [[nodiscard]] Value Get() noexcept {
    if (failed_ || rest_.size() < sizeof(Value)) {
      failed_ = true;
      return Value{0};
    }
    std::uint64_t value = 0;
    unsigned shift = 0;
    for (const std::byte byte : rest_.first(sizeof(Value))) {
      value |= std::to_integer<std::uint64_t>(byte) << shift;
      shift += kBitsPerByte;
    }
    rest_ = rest_.subspan(sizeof(Value));
    return static_cast<Value>(value);
  }
  [[nodiscard]] std::wstring GetText(std::uint32_t units, std::size_t most) {
    if (failed_ || units > most || rest_.size() < units * sizeof(std::uint16_t)) {
      failed_ = true;
      return {};
    }
    std::wstring text;
    text.reserve(units);
    for (std::uint32_t i = 0; i < units; ++i) {
      text.push_back(static_cast<wchar_t>(Get<std::uint16_t>()));
    }
    return text;
  }
  // Whether every read succeeded and nothing is left.
  [[nodiscard]] bool Done() const noexcept { return !failed_ && rest_.empty(); }

 private:
  std::span<const std::byte> rest_;
  bool failed_ = false;
};

[[nodiscard]] std::vector<std::byte> Message(MessageKind kind, std::uint32_t id,
                                             std::vector<std::byte> body) {
  Writer message(kMessageHeaderBytes + body.size());
  message.Put(kMark);
  message.Put(kMessageVersion);
  message.Put(static_cast<std::uint16_t>(kind));
  message.Put(id);
  message.Put(static_cast<std::uint32_t>(body.size()));
  std::vector<std::byte> bytes = message.Take();
  bytes.insert(bytes.end(), body.begin(), body.end());
  return bytes;
}

[[nodiscard]] bool IsPath(std::wstring_view text) noexcept {
  return text.size() <= kMostPathUnits && !text.contains(L'\0');
}

[[nodiscard]] bool IsRequest(const SymbolRequest& request) noexcept {
  return request.image != 0 && request.replied != 0 && !request.image_path.empty() &&
         IsPath(request.image_path) && IsPath(request.pdb_folder);
}

[[nodiscard]] std::vector<std::byte> FailureBody(const SymbolFailure& failure) {
  const std::wstring_view operation =
      std::wstring_view(failure.error.operation()).substr(0, kMostErrorUnits);
  Writer body(kMessageHeaderBytes + (operation.size() * sizeof(std::uint16_t)));
  body.Put(static_cast<std::uint32_t>(failure.no_session ? Outcome::kNoSession : Outcome::kFailed));
  body.Put(static_cast<std::uint32_t>(failure.error.kind()));
  body.Put(failure.error.code());
  body.Put(static_cast<std::uint32_t>(operation.size()));
  body.PutText(operation);
  return body.Take();
}

[[nodiscard]] std::vector<std::byte> FoundBody(const FoundSymbol& found) {
  const std::wstring_view name = std::wstring_view(found.name).substr(0, kMostNameUnits);
  Writer body(kMostReplyBody);
  body.Put(static_cast<std::uint32_t>(Outcome::kFound));
  body.Put(static_cast<std::uint32_t>(found.source));
  body.Put(static_cast<std::uint32_t>(found.offset));
  body.Put(static_cast<std::uint32_t>(name.size()));
  body.Put(static_cast<std::uint32_t>(found.pdb.size()));
  body.PutText(name);
  body.PutText(found.pdb);
  return body.Take();
}

// The error that ends a reply; nullopt for a number that is no ErrorKind.
[[nodiscard]] std::optional<Error> ReadError(Reader& reader) {
  const auto kind = reader.Get<std::uint32_t>();
  const auto code = reader.Get<std::uint32_t>();
  const auto units = reader.Get<std::uint32_t>();
  std::wstring operation = VisibleText(reader.GetText(units, kMostErrorUnits));
  if (!reader.Done()) {
    return std::nullopt;
  }
  switch (kind) {
    case static_cast<std::uint32_t>(ErrorKind::kWin32):
      return Error::Win32(code, std::move(operation));
    case static_cast<std::uint32_t>(ErrorKind::kNtStatus):
      return Error::NtStatus(static_cast<std::int32_t>(code), std::move(operation));
    case static_cast<std::uint32_t>(ErrorKind::kHResult):
      return Error::HResult(static_cast<std::int32_t>(code), std::move(operation));
    default:
      return std::nullopt;
  }
}

[[nodiscard]] std::optional<SymbolReply> ParseFound(Reader& reader) {
  const auto source = reader.Get<std::uint32_t>();
  const auto offset = reader.Get<std::uint32_t>();
  const auto name_units = reader.Get<std::uint32_t>();
  const auto pdb_units = reader.Get<std::uint32_t>();
  std::wstring name = reader.GetText(name_units, kMostNameUnits);
  std::wstring pdb = reader.GetText(pdb_units, kMostPathUnits);
  if (!reader.Done() || source > static_cast<std::uint32_t>(SymbolSource::kOther)) {
    return std::nullopt;
  }
  return FoundSymbol{.name = VisibleText(std::move(name)),
                     .offset = offset,
                     .source = static_cast<SymbolSource>(source),
                     .pdb = VisibleText(std::move(pdb))};
}

[[nodiscard]] std::optional<SymbolReply> ParseFailure(Reader& reader, bool no_session) {
  std::optional<Error> error = ReadError(reader);
  if (!error) {
    return std::nullopt;
  }
  return SymbolFailure{.no_session = no_session, .error = *std::move(error)};
}

}  // namespace

Result<std::vector<std::byte>> EncodeRequest(const SymbolRequest& request) {
  if (!IsRequest(request)) {
    return std::unexpected(Error::Win32(kInvalidData, L"symbol request"));
  }
  Writer body(kMostRequestBody);
  body.Put(request.rva);
  body.Put(request.image);
  body.Put(request.replied);
  body.Put(static_cast<std::uint32_t>(request.image_path.size()));
  body.Put(static_cast<std::uint32_t>(request.pdb_folder.size()));
  body.PutText(request.image_path);
  body.PutText(request.pdb_folder);
  return Message(MessageKind::kRequest, request.id, body.Take());
}

std::vector<std::byte> EncodeReply(std::uint32_t id, const SymbolReply& reply) {
  const auto failed = [id](const SymbolFailure& failure) {
    return Message(MessageKind::kReply, id, FailureBody(failure));
  };
  if (const auto* failure = std::get_if<SymbolFailure>(&reply)) {
    return failed(*failure);
  }
  const auto& found = std::get<FoundSymbol>(reply);
  if (found.offset > std::numeric_limits<std::uint32_t>::max() ||
      found.pdb.size() > kMostPathUnits) {
    return failed({.error = Error::Win32(kInvalidData, L"symbol reply")});
  }
  return Message(MessageKind::kReply, id, FoundBody(found));
}

std::optional<MessageHeader> ParseMessageHeader(
    std::span<const std::byte, kMessageHeaderBytes> bytes, MessageKind kind) {
  Reader reader(bytes);
  const auto mark = reader.Get<std::uint32_t>();
  const auto version = reader.Get<std::uint16_t>();
  const auto got = reader.Get<std::uint16_t>();
  const auto id = reader.Get<std::uint32_t>();
  const auto body = reader.Get<std::uint32_t>();
  if (mark != kMark || version != kMessageVersion || got != static_cast<std::uint16_t>(kind) ||
      body > (kind == MessageKind::kRequest ? kMostRequestBody : kMostReplyBody)) {
    return std::nullopt;
  }
  return MessageHeader{.id = id, .body = body};
}

std::optional<SymbolRequest> ParseRequestBody(std::uint32_t id, std::span<const std::byte> body) {
  Reader reader(body);
  SymbolRequest request{.id = id};
  request.rva = reader.Get<std::uint32_t>();
  request.image = reader.Get<std::uint64_t>();
  request.replied = reader.Get<std::uint64_t>();
  const auto image_units = reader.Get<std::uint32_t>();
  const auto pdb_units = reader.Get<std::uint32_t>();
  request.image_path = reader.GetText(image_units, kMostPathUnits);
  request.pdb_folder = reader.GetText(pdb_units, kMostPathUnits);
  if (!reader.Done() || !IsRequest(request)) {
    return std::nullopt;
  }
  return request;
}

std::optional<SymbolReply> ParseReplyBody(std::span<const std::byte> body) {
  Reader reader(body);
  switch (reader.Get<std::uint32_t>()) {
    case static_cast<std::uint32_t>(Outcome::kFound):
      return ParseFound(reader);
    case static_cast<std::uint32_t>(Outcome::kFailed):
      return ParseFailure(reader, false);
    case static_cast<std::uint32_t>(Outcome::kNoSession):
      return ParseFailure(reader, true);
    default:
      return std::nullopt;
  }
}

}  // namespace qi::native
