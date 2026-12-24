// The payload walker, the classic fixed layouts and the capture decoders over an input that
// describes a source, a layout and a payload (etw_payload_input.h). Any input ends with every
// field located inside the payload or failed, and each decoder's answer, without a crash or a read
// outside the input.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "etw_payload_input.h"
#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/kernel_disk.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/payload_reader.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::etw::fuzz {
namespace {

constexpr std::size_t kHeaderBytes = 4;
constexpr std::size_t kFieldBytes = 8;
constexpr std::size_t kMaxFields = 32;
constexpr std::uint8_t kNoIndex = 0xFF;
constexpr std::uint16_t kStructType = 0xFFFF;
constexpr unsigned kByteBits = 8;
constexpr std::size_t kFlagsAt = 2;
constexpr std::size_t kCountAt = 3;
constexpr std::size_t kLengthIndexAt = 6;  // In a field's eight bytes.
constexpr std::size_t kCountIndexAt = 7;
constexpr unsigned kSourceShift = 1;
constexpr unsigned kSourceMask = 0x7;
constexpr unsigned kNoSchemaBit = 0x10;
constexpr unsigned kDiskBit = 0x20;
constexpr unsigned kVersionShift = 6;
constexpr std::uint32_t kErrorNotFound = 1168;
constexpr unsigned kLowByte = 0xFF;

constexpr std::array<std::wstring_view, 6> kNetworkNames{L"PID",   L"size",  L"daddr",
                                                         L"saddr", L"dport", L"sport"};
constexpr std::array<std::wstring_view, 14> kFileNames{
    L"Irp",           L"FileObject",       L"FileKey",     L"IssuingThreadId",
    L"CreateOptions", L"CreateAttributes", L"ShareAccess", L"FileName",
    L"ByteOffset",    L"IOSize",           L"InfoClass",   L"FilePath",
    L"Status",        L"ExtraInformation"};
constexpr std::array<std::wstring_view, 13> kRegistryNames{
    L"Status",    L"KeyObject", L"BaseObject", L"Disposition", L"RelativeName",
    L"BaseName",  L"KeyName",   L"ValueName",  L"Type",        L"DataSize",
    L"InfoClass", L"Index",     L"KeyHandle"};
constexpr std::array<std::wstring_view, 7> kProcessNames{
    L"ProcessID", L"ParentProcessID", L"ImageName", L"ExitCode",
    L"ThreadID",  L"ImageBase",       L"ImageSize"};
constexpr std::array<std::wstring_view, 9> kKernelFileNames{
    L"FileObject",    L"FileName",       L"FileKey",     L"IrpPtr",  L"TTID",
    L"CreateOptions", L"FileAttributes", L"ShareAccess", L"OpenPath"};
constexpr std::array<std::wstring_view, 3> kKernelRegistryNames{L"KeyHandle", L"Status",
                                                                L"KeyName"};
constexpr std::array<std::wstring_view, 6> kKernelProcessNames{L"UniqueProcessKey", L"ProcessId",
                                                               L"ParentId",         L"ExitStatus",
                                                               L"ImageFileName",    L"CommandLine"};

[[nodiscard]] std::uint16_t Word(std::span<const std::byte> bytes) {
  return static_cast<std::uint16_t>(static_cast<unsigned>(bytes.front()) |
                                    (static_cast<unsigned>(bytes.back()) << kByteBits));
}

[[nodiscard]] std::byte At(std::span<const std::byte> bytes, std::size_t index) {
  return bytes.subspan(index, 1).front();
}

[[nodiscard]] std::optional<std::size_t> IndexOf(std::byte value) {
  if (static_cast<std::uint8_t>(value) == kNoIndex) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(value);
}

[[nodiscard]] native::Guid ProviderOf(PayloadSource source) {
  switch (source) {
    case PayloadSource::kNetwork:
      return kKernelNetworkProvider;
    case PayloadSource::kFile:
      return capture::kKernelFileProvider;
    case PayloadSource::kRegistry:
      return capture::kKernelRegistryProvider;
    case PayloadSource::kProcess:
      return capture::kKernelProcessProvider;
    case PayloadSource::kKernelFile:
      return kFileIoClass;
    case PayloadSource::kKernelRegistry:
      return kRegistryClass;
    case PayloadSource::kKernelProcess:
      return kProcessClass;
    case PayloadSource::kKernelImage:
      return kImageClass;
    case PayloadSource::kDisk:
      return kKernelDiskProvider;
  }
  return {};
}

[[nodiscard]] bool IsClassic(PayloadSource source) {
  return source == PayloadSource::kKernelFile || source == PayloadSource::kKernelRegistry ||
         source == PayloadSource::kKernelProcess || source == PayloadSource::kKernelImage;
}

}  // namespace

std::span<const std::wstring_view> FieldNames(PayloadSource source) {
  switch (source) {
    case PayloadSource::kNetwork:
      return kNetworkNames;
    case PayloadSource::kFile:
      return kFileNames;
    case PayloadSource::kRegistry:
      return kRegistryNames;
    case PayloadSource::kProcess:
      return kProcessNames;
    case PayloadSource::kKernelFile:
      return kKernelFileNames;
    case PayloadSource::kKernelRegistry:
      return kKernelRegistryNames;
    case PayloadSource::kKernelProcess:
      return kKernelProcessNames;
    case PayloadSource::kKernelImage:
    case PayloadSource::kDisk:  // Read at fixed offsets.
      return {};
  }
  return {};
}

std::optional<PayloadInput> ReadPayloadInput(std::span<const std::byte> input) {
  if (input.size() < kHeaderBytes) {
    return std::nullopt;
  }
  PayloadInput parsed;
  parsed.id = Word(input.first(2));
  const auto flags = static_cast<unsigned>(At(input, kFlagsAt));
  parsed.pointer_size = (flags & 1U) != 0 ? sizeof(std::uint32_t) : sizeof(std::uint64_t);
  parsed.source =
      static_cast<PayloadSource>(((flags >> kSourceShift) & kSourceMask) % kPayloadSourceCount);
  parsed.no_schema = (flags & kNoSchemaBit) != 0;
  if ((flags & kDiskBit) != 0) {
    parsed.source = PayloadSource::kDisk;
    parsed.version = static_cast<std::uint8_t>(flags >> kVersionShift);
  }
  const std::size_t fields = static_cast<std::size_t>(At(input, kCountAt)) % (kMaxFields + 1);
  if (input.size() < kHeaderBytes + (fields * kFieldBytes)) {
    return std::nullopt;
  }
  const std::span<const std::wstring_view> names = FieldNames(parsed.source);
  for (std::size_t i = 0; i < fields; ++i) {
    const std::span<const std::byte> bytes =
        input.subspan(kHeaderBytes + (i * kFieldBytes), kFieldBytes);
    native::EtwField field;
    field.name =
        i < names.size() ? std::wstring(names.subspan(i, 1).front()) : std::format(L"f{}", i);
    const std::uint16_t type = Word(bytes.first(2));
    field.is_struct = type == kStructType;
    field.in_type = field.is_struct ? 0 : type;
    field.length = Word(bytes.subspan(2, 2));
    field.count = Word(bytes.subspan(4, 2));
    field.length_from = IndexOf(At(bytes, kLengthIndexAt));
    field.count_from = IndexOf(At(bytes, kCountIndexAt));
    parsed.layout.fields.push_back(std::move(field));
  }
  parsed.payload = input.subspan(kHeaderBytes + (fields * kFieldBytes));
  return parsed;
}

native::EtwEvent EventOf(const PayloadInput& input) {
  native::EtwEvent event;
  event.provider = ProviderOf(input.source);
  if (IsClassic(input.source)) {
    event.opcode = static_cast<std::uint8_t>(input.id & kLowByte);
  } else {
    event.id = input.id;
    event.version = input.version;
  }
  event.pointer_size = input.pointer_size;
  event.payload = input.payload;
  return event;
}

Result<std::optional<capture::Draft>> DecodeInput(const PayloadInput& input) {
  const native::EtwLayout& layout = input.layout;
  const bool no_schema = input.no_schema;
  SchemaCache schemas([&layout, no_schema](const native::EtwEvent&) -> Result<native::EtwLayout> {
    if (no_schema) {
      return std::unexpected(Error::Win32(kErrorNotFound, L"no schema"));
    }
    return layout;
  });
  const native::EtwEvent event = EventOf(input);
  const std::vector<std::unique_ptr<capture::Decoder>> decoders =
      IsClassic(input.source) ? capture::KernelDecoders() : capture::ManifestDecoders();
  for (const std::unique_ptr<capture::Decoder>& decoder : decoders) {
    if (decoder->Reads(event.provider)) {
      return decoder->Decode(event, schemas);
    }
  }
  return std::nullopt;
}

int EtwPayloadOneInput(const std::uint8_t* data, std::size_t size) {
  const std::optional<PayloadInput> input = ReadPayloadInput(std::as_bytes(std::span(data, size)));
  if (!input) {
    return 0;
  }
  const PayloadReader reader(input->layout, input->payload, input->pointer_size);
  for (const native::EtwField& field : input->layout.fields) {
    const Result<FieldExtent> extent = reader.Extent(field.name);
    if (extent && extent->offset + extent->size > input->payload.size()) {
      std::abort();
    }
  }
  if (input->source == PayloadSource::kNetwork) {
    [[maybe_unused]] const Result<std::optional<NetworkEvent>> decoded =
        KernelNetworkDecoder::Decode(input->id, input->layout, input->payload, input->pointer_size);
  }
  if (input->source == PayloadSource::kDisk) {
    [[maybe_unused]] const Result<std::optional<DiskEvent>> transfer =
        DecodeKernelDisk(EventOf(*input));
  }
  [[maybe_unused]] const Result<MapFileFields> map =
      ReadMapFile(input->payload, input->pointer_size);
  if (const Result<FileNameFields> name = ReadFileName(input->payload, input->pointer_size);
      name && name->name.size() > input->payload.size()) {
    std::abort();
  }
  if (const Result<ImageFields> image = ReadImage(input->payload, input->pointer_size);
      image && image->name.size() > input->payload.size()) {
    std::abort();
  }
  [[maybe_unused]] const Result<std::optional<capture::Draft>> draft = DecodeInput(*input);
  return 0;
}

}  // namespace qi::etw::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls EtwPayloadOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::etw::fuzz::EtwPayloadOneInput(data, size);
}
#endif
