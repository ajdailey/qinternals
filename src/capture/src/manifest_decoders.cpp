// The manifest session's decoders. Field names and event ids are those the providers' manifests
// carry (TDH), as read on 26300.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "decode_support.h"
#include "payload_fields.h"
#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {
namespace {

using detail::EventName;
using detail::FieldCollector;
using detail::PayloadFields;
using detail::SetPart;
using detail::SetStatus;
using detail::StartDraft;
using detail::WithLayout;

struct IdOperation {
  std::uint16_t id;
  Operation operation;
};

[[nodiscard]] std::optional<Operation> Find(std::span<const IdOperation> table, std::uint16_t id) {
  const auto found = std::ranges::find(table, id, &IdOperation::id);
  return found != table.end() ? std::optional<Operation>(found->operation) : std::nullopt;
}

[[nodiscard]] EventName What(std::wstring_view provider, const native::EtwEvent& event) {
  return {.source = provider,
          .number_kind = L"event",
          .number = event.id,
          .version = static_cast<unsigned>(event.version)};
}

// Kernel-File.
constexpr std::uint16_t kFileNameCreate = 10;
constexpr std::uint16_t kFileNameDelete = 11;
constexpr std::uint16_t kFileCreate = 12;
constexpr std::uint16_t kFileOperationEnd = 24;
constexpr std::uint16_t kFileCreateNewFile = 30;

constexpr std::array kFileOperations{
    IdOperation{.id = kFileCreate, .operation = Operation::kFileCreate},
    IdOperation{.id = 13, .operation = Operation::kFileCleanup},
    IdOperation{.id = 14, .operation = Operation::kFileClose},
    IdOperation{.id = 15, .operation = Operation::kFileRead},
    IdOperation{.id = 16, .operation = Operation::kFileWrite},
    IdOperation{.id = 17, .operation = Operation::kFileSetInformation},
    IdOperation{.id = 18, .operation = Operation::kFileSetDelete},
    IdOperation{.id = 19, .operation = Operation::kFileRename},
    IdOperation{.id = 20, .operation = Operation::kFileDirEnum},
    IdOperation{.id = 21, .operation = Operation::kFileFlush},
    IdOperation{.id = 22, .operation = Operation::kFileQueryInformation},
    IdOperation{.id = 23, .operation = Operation::kFileFsctl},
    IdOperation{.id = kFileOperationEnd, .operation = Operation::kFileOperationEnd},
    IdOperation{.id = 25, .operation = Operation::kFileDirNotify},
    IdOperation{.id = 26, .operation = Operation::kFileDeletePath},
    IdOperation{.id = 27, .operation = Operation::kFileRenamePath},
    IdOperation{.id = 28, .operation = Operation::kFileSetLinkPath},
    IdOperation{.id = 29, .operation = Operation::kFileRename},
    IdOperation{.id = 31, .operation = Operation::kFileSetSecurity},
    IdOperation{.id = 32, .operation = Operation::kFileQuerySecurity},
    IdOperation{.id = 33, .operation = Operation::kFileSetEa},
    IdOperation{.id = 34, .operation = Operation::kFileQueryEa},
};

// Kernel-File: name records (10, 11 and the rundown's, which carry FileKey and FileName without
// an Irp), the IRP operations and their OperationEnd (24). CreateNewFile (30) repeats a create.
class FileDecoder final : public Decoder {
 public:
  [[nodiscard]] bool Reads(const native::Guid& provider) const override {
    return provider == kKernelFileProvider;
  }

  [[nodiscard]] Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                    etw::SchemaCache& schemas) const override {
    if (event.id == kFileCreateNewFile) {
      return std::nullopt;
    }
    const EventName what = What(L"Kernel-File", event);
    const std::optional<Operation> operation = Find(kFileOperations, event.id);
    if (!operation) {
      return Name(event, schemas, what);
    }
    return WithLayout(
        event, schemas, what, StartDraft(event, Source::kFile, *operation),
        [op = *operation](FieldCollector& read, Draft& draft) {
          RawRecord& record = draft.record;
          record.irp = read.Unsigned(L"Irp");
          if (op == Operation::kFileOperationEnd) {
            SetStatus(draft, read.Unsigned(L"Status"));
            record.value = read.Optional(L"ExtraInformation");
            return;
          }
          record.object = read.Unsigned(L"FileObject");
          record.key = read.Optional(L"FileKey");
          if (const std::uint64_t issuing = read.Optional(L"IssuingThreadId"); issuing != 0) {
            record.tid = static_cast<std::uint32_t>(issuing);
          }
          switch (op) {
            case Operation::kFileCreate:
              record.info = static_cast<std::uint32_t>(read.Unsigned(L"CreateOptions"));
              record.info2 = static_cast<std::uint32_t>(read.Optional(L"CreateAttributes"));
              record.value2 = read.Optional(L"ShareAccess");
              SetPart(draft, Part::kName, read.Text(L"FileName"));
              return;
            case Operation::kFileRead:
            case Operation::kFileWrite:
              record.value = read.Unsigned(L"ByteOffset");
              record.size = static_cast<std::uint32_t>(read.Unsigned(L"IOSize"));
              return;
            case Operation::kFileDirEnum:
            case Operation::kFileDirNotify:
              record.info = static_cast<std::uint32_t>(read.Optional(L"InfoClass"));
              SetPart(draft, Part::kName, read.OptionalText(L"FileName"));
              return;
            case Operation::kFileDeletePath:
            case Operation::kFileRenamePath:
            case Operation::kFileSetLinkPath:
              record.info = static_cast<std::uint32_t>(read.Optional(L"InfoClass"));
              SetPart(draft, Part::kDetail, read.Text(L"FilePath"));
              return;
            default:
              record.info = static_cast<std::uint32_t>(read.Optional(L"InfoClass"));
              return;
          }
        });
  }

 private:
  [[nodiscard]] static Result<std::optional<Draft>> Name(const native::EtwEvent& event,
                                                         etw::SchemaCache& schemas,
                                                         EventName what) {
    const Operation operation =
        event.id == kFileNameDelete ? Operation::kFileNameDelete : Operation::kFileName;
    const bool known = event.id == kFileNameCreate || event.id == kFileNameDelete;
    const Result<std::shared_ptr<const native::EtwLayout>> layout =
        known ? schemas.Find(event) : schemas.FindOther(event);
    if (!layout) {
      return std::unexpected(Error::Win32(
          layout.error().code(), std::format(L"{}: {}", what.Text(), layout.error().operation())));
    }
    if (!known) {
      // Another id names a file key only in the rundown's shape.
      const auto has = [&layout](std::wstring_view name) {
        return std::ranges::find((*layout)->fields, name, &native::EtwField::name) !=
               (*layout)->fields.end();
      };
      if (!has(L"FileKey") || !has(L"FileName") || has(L"Irp")) {
        return std::nullopt;
      }
    }
    return WithLayout(event, **layout, what, StartDraft(event, Source::kFile, operation),
                      [](FieldCollector& read, Draft& draft) {
                        draft.record.key = read.Unsigned(L"FileKey");
                        draft.record.object = read.Optional(L"FileObject");
                        SetPart(draft, Part::kName, read.Text(L"FileName"));
                      });
  }
};

// Kernel-Registry.
constexpr std::uint16_t kRegCreateKey = 1;
constexpr std::uint16_t kRegOpenKey = 2;

constexpr std::array kRegistryOperations{
    IdOperation{.id = kRegCreateKey, .operation = Operation::kRegCreateKey},
    IdOperation{.id = kRegOpenKey, .operation = Operation::kRegOpenKey},
    IdOperation{.id = 3, .operation = Operation::kRegDeleteKey},
    IdOperation{.id = 4, .operation = Operation::kRegQueryKey},
    IdOperation{.id = 5, .operation = Operation::kRegSetValue},
    IdOperation{.id = 6, .operation = Operation::kRegDeleteValue},
    IdOperation{.id = 7, .operation = Operation::kRegQueryValue},
    IdOperation{.id = 8, .operation = Operation::kRegEnumKey},
    IdOperation{.id = 9, .operation = Operation::kRegEnumValue},
    IdOperation{.id = 10, .operation = Operation::kRegQueryMultipleValue},
    IdOperation{.id = 11, .operation = Operation::kRegSetInfoKey},
    IdOperation{.id = 12, .operation = Operation::kRegFlushKey},
    IdOperation{.id = 13, .operation = Operation::kRegCloseKey},
    IdOperation{.id = 14, .operation = Operation::kRegQuerySecurity},
    IdOperation{.id = 15, .operation = Operation::kRegSetSecurity},
};

// Kernel-Registry: the fifteen key and value operations, and the key name records (KeyHandle and
// KeyName without a Status). Set-value data is not read (not captured).
class RegistryDecoder final : public Decoder {
 public:
  [[nodiscard]] bool Reads(const native::Guid& provider) const override {
    return provider == kKernelRegistryProvider;
  }

  [[nodiscard]] Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                    etw::SchemaCache& schemas) const override {
    const EventName what = What(L"Kernel-Registry", event);
    const std::optional<Operation> operation = Find(kRegistryOperations, event.id);
    if (!operation) {
      return KeyName(event, schemas, what);
    }
    return WithLayout(event, schemas, what, StartDraft(event, Source::kRegistry, *operation),
                      [op = *operation](FieldCollector& read, Draft& draft) {
                        RawRecord& record = draft.record;
                        if (const std::optional<std::uint64_t> status = read.IfPresent(L"Status")) {
                          SetStatus(draft, *status);
                        }
                        record.object = read.Optional(L"KeyObject");
                        switch (op) {
                          case Operation::kRegCreateKey:
                          case Operation::kRegOpenKey:
                            record.key = read.Optional(L"BaseObject");
                            record.info = static_cast<std::uint32_t>(read.Optional(L"Disposition"));
                            SetPart(draft, Part::kName, read.OptionalText(L"RelativeName"));
                            SetPart(draft, Part::kDetail, read.OptionalText(L"BaseName"));
                            return;
                          case Operation::kRegSetValue:
                            record.info = static_cast<std::uint32_t>(read.Optional(L"Type"));
                            record.size = static_cast<std::uint32_t>(read.Optional(L"DataSize"));
                            SetPart(draft, Part::kName, read.OptionalText(L"KeyName"));
                            SetPart(draft, Part::kDetail, read.OptionalText(L"ValueName"));
                            return;
                          case Operation::kRegDeleteValue:
                          case Operation::kRegQueryValue:
                            record.info = static_cast<std::uint32_t>(read.Optional(L"InfoClass"));
                            SetPart(draft, Part::kName, read.OptionalText(L"KeyName"));
                            SetPart(draft, Part::kDetail, read.OptionalText(L"ValueName"));
                            return;
                          default:
                            record.info = static_cast<std::uint32_t>(read.Optional(L"InfoClass"));
                            record.info2 = static_cast<std::uint32_t>(read.Optional(L"Index"));
                            SetPart(draft, Part::kName, read.OptionalText(L"KeyName"));
                            return;
                        }
                      });
  }

 private:
  [[nodiscard]] static Result<std::optional<Draft>> KeyName(const native::EtwEvent& event,
                                                            etw::SchemaCache& schemas,
                                                            EventName what) {
    const Result<std::shared_ptr<const native::EtwLayout>> layout = schemas.FindOther(event);
    if (!layout) {
      return std::unexpected(layout.error());
    }
    const auto has = [&layout](std::wstring_view name) {
      return std::ranges::find((*layout)->fields, name, &native::EtwField::name) !=
             (*layout)->fields.end();
    };
    if (!has(L"KeyHandle") || !has(L"KeyName") || has(L"Status")) {
      return std::nullopt;
    }
    return WithLayout(event, **layout, what,
                      StartDraft(event, Source::kRegistry, Operation::kRegKeyName),
                      [](FieldCollector& read, Draft& draft) {
                        draft.record.object = read.Unsigned(L"KeyHandle");
                        SetPart(draft, Part::kName, read.Text(L"KeyName"));
                      });
  }
};

// Kernel-Process.
constexpr std::array kProcessOperations{
    IdOperation{.id = 1, .operation = Operation::kProcessStart},
    IdOperation{.id = 2, .operation = Operation::kProcessStop},
    IdOperation{.id = 3, .operation = Operation::kThreadStart},
    IdOperation{.id = 4, .operation = Operation::kThreadStop},
    IdOperation{.id = 5, .operation = Operation::kImageLoad},
    IdOperation{.id = 6, .operation = Operation::kImageUnload},
};

// Kernel-Process: process start and stop, thread start and stop, image load and unload. The
// record's PID is the payload's ProcessID; the header's thread stays the record's.
class ProcessDecoder final : public Decoder {
 public:
  [[nodiscard]] bool Reads(const native::Guid& provider) const override {
    return provider == kKernelProcessProvider;
  }

  [[nodiscard]] Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                    etw::SchemaCache& schemas) const override {
    const std::optional<Operation> operation = Find(kProcessOperations, event.id);
    if (!operation) {
      return std::nullopt;
    }
    return WithLayout(event, schemas, What(L"Kernel-Process", event),
                      StartDraft(event, Source::kProcess, *operation),
                      [op = *operation](FieldCollector& read, Draft& draft) {
                        RawRecord& record = draft.record;
                        record.pid = static_cast<std::uint32_t>(read.Unsigned(L"ProcessID"));
                        switch (op) {
                          case Operation::kProcessStart:
                            record.info2 =
                                static_cast<std::uint32_t>(read.Unsigned(L"ParentProcessID"));
                            record.value = read.Optional(L"CreateTime");
                            SetPart(draft, Part::kName, read.Text(L"ImageName"));
                            return;
                          case Operation::kProcessStop:
                            record.info2 = static_cast<std::uint32_t>(read.Optional(L"ExitCode"));
                            return;
                          case Operation::kThreadStart:
                          case Operation::kThreadStop:
                            record.value = read.Unsigned(L"ThreadID");
                            return;
                          case Operation::kImageUnload:
                            record.key = read.Unsigned(L"ImageBase");
                            record.value = read.Optional(L"ImageSize");
                            return;
                          default:
                            record.key = read.Unsigned(L"ImageBase");
                            record.value = read.Unsigned(L"ImageSize");
                            SetPart(draft, Part::kName, read.Text(L"ImageName"));
                            return;
                        }
                      });
  }
};

// Kernel-Network.
struct NetworkOperation {
  std::uint16_t id;
  Operation operation;
  bool ipv6;
};

constexpr std::array kNetworkOperations{
    NetworkOperation{.id = 10, .operation = Operation::kTcpSend, .ipv6 = false},
    NetworkOperation{.id = 11, .operation = Operation::kTcpReceive, .ipv6 = false},
    NetworkOperation{.id = 12, .operation = Operation::kTcpConnect, .ipv6 = false},
    NetworkOperation{.id = 13, .operation = Operation::kTcpDisconnect, .ipv6 = false},
    NetworkOperation{.id = 14, .operation = Operation::kTcpRetransmit, .ipv6 = false},
    NetworkOperation{.id = 15, .operation = Operation::kTcpAccept, .ipv6 = false},
    NetworkOperation{.id = 16, .operation = Operation::kTcpReconnect, .ipv6 = false},
    NetworkOperation{.id = 18, .operation = Operation::kTcpCopy, .ipv6 = false},
    NetworkOperation{.id = 26, .operation = Operation::kTcpSend, .ipv6 = true},
    NetworkOperation{.id = 27, .operation = Operation::kTcpReceive, .ipv6 = true},
    NetworkOperation{.id = 28, .operation = Operation::kTcpConnect, .ipv6 = true},
    NetworkOperation{.id = 29, .operation = Operation::kTcpDisconnect, .ipv6 = true},
    NetworkOperation{.id = 30, .operation = Operation::kTcpRetransmit, .ipv6 = true},
    NetworkOperation{.id = 31, .operation = Operation::kTcpAccept, .ipv6 = true},
    NetworkOperation{.id = 32, .operation = Operation::kTcpReconnect, .ipv6 = true},
    NetworkOperation{.id = 34, .operation = Operation::kTcpCopy, .ipv6 = true},
    NetworkOperation{.id = 42, .operation = Operation::kUdpSend, .ipv6 = false},
    NetworkOperation{.id = 43, .operation = Operation::kUdpReceive, .ipv6 = false},
    NetworkOperation{.id = 58, .operation = Operation::kUdpSend, .ipv6 = true},
    NetworkOperation{.id = 59, .operation = Operation::kUdpReceive, .ipv6 = true},
};

constexpr std::size_t kIpv4Bytes = 4;
constexpr unsigned kByteBits = 8;
constexpr unsigned kPortBits = 16;
constexpr std::uint64_t kLowByte = 0xFF;

// A port as the payload carries it, network order read little-endian, in host order.
[[nodiscard]] std::uint32_t HostPort(std::uint64_t wire) {
  return static_cast<std::uint32_t>(((wire & kLowByte) << kByteBits) |
                                    ((wire >> kByteBits) & kLowByte));
}

// Kernel-Network: TCP and UDP sends and receives and the TCP connection events, IPv4 and IPv6.
// The record's PID is the payload's PID. The name part holds saddr, the detail part daddr (4 or 16
// bytes); `info` holds sport in its high 16 bits and dport in its low, in host order.
class NetworkDecoder final : public Decoder {
 public:
  [[nodiscard]] bool Reads(const native::Guid& provider) const override {
    return provider == etw::kKernelNetworkProvider;
  }

  [[nodiscard]] Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                    etw::SchemaCache& schemas) const override {
    const auto found = std::ranges::find(kNetworkOperations, event.id, &NetworkOperation::id);
    if (found == kNetworkOperations.end()) {
      return std::nullopt;
    }
    const EventName what = What(L"Kernel-Network", event);
    Draft draft = StartDraft(event, Source::kNetwork, found->operation);
    if (found->ipv6) {
      draft.record.flags = static_cast<std::uint8_t>(draft.record.flags | record_flag::kIpv6);
    }
    const std::size_t address = found->ipv6 ? etw::kNetworkAddressBytes : kIpv4Bytes;
    Result<std::optional<Draft>> decoded =
        WithLayout(event, schemas, what, draft, [](FieldCollector& read, Draft& filled) {
          RawRecord& record = filled.record;
          record.pid = static_cast<std::uint32_t>(read.Unsigned(L"PID"));
          record.size = static_cast<std::uint32_t>(read.Unsigned(L"size"));
          SetPart(filled, Part::kName, read.Text(L"saddr"));
          SetPart(filled, Part::kDetail, read.Text(L"daddr"));
          record.info =
              (HostPort(read.Unsigned(L"sport")) << kPortBits) | HostPort(read.Unsigned(L"dport"));
        });
    if (decoded && *decoded) {
      const Draft& done = **decoded;
      if (done.parts.at(PartIndex(Part::kName)).size() != address ||
          done.parts.at(PartIndex(Part::kDetail)).size() != address) {
        return std::unexpected(
            Error::Win32(kErrorInvalidData,
                         std::format(L"{}: addresses are not {} bytes", what.Text(), address)));
      }
    }
    return decoded;
  }

 private:
  static constexpr std::uint32_t kErrorInvalidData = 13;  // ERROR_INVALID_DATA
};

// Kernel-EventTracing: event 18, without a payload, whose stack is the user part of the stack with
// the same match id.
class UserStackDecoder final : public Decoder {
 public:
  [[nodiscard]] bool Reads(const native::Guid& provider) const override {
    return provider == kKernelEventTracingProvider;
  }

  [[nodiscard]] Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                    etw::SchemaCache& /*schemas*/) const override {
    constexpr std::uint16_t kUserStack = 18;
    if (event.id != kUserStack || event.stack_match == 0) {
      return std::nullopt;
    }
    return StartDraft(event, Source::kEventTracing, Operation::kUserStack);
  }
};

[[nodiscard]] std::vector<std::uint16_t> StackEvents(std::span<const IdOperation> table) {
  std::vector<std::uint16_t> ids;
  for (const IdOperation& entry : table) {
    if (MakesRow(entry.operation)) {
      ids.push_back(entry.id);
    }
  }
  return ids;
}

}  // namespace

std::vector<std::uint16_t> FileStackEvents() { return StackEvents(kFileOperations); }

std::vector<std::uint16_t> RegistryStackEvents() { return StackEvents(kRegistryOperations); }

std::vector<std::unique_ptr<Decoder>> ManifestDecoders() {
  std::vector<std::unique_ptr<Decoder>> decoders;
  decoders.push_back(std::make_unique<FileDecoder>());
  decoders.push_back(std::make_unique<RegistryDecoder>());
  decoders.push_back(std::make_unique<ProcessDecoder>());
  decoders.push_back(std::make_unique<NetworkDecoder>());
  decoders.push_back(std::make_unique<UserStackDecoder>());
  return decoders;
}

}  // namespace qi::capture
