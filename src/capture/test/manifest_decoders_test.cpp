// The manifest session's decoders over synthetic events: each operation's fields land where the
// table of docs/records.md puts them; a cut payload, a missing field and an event version with no
// schema are decode failures; events no later stage needs decode to nothing.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/schema_cache.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

using test::EventBuilder;
using test::kMockPid;
using test::kMockTid;
using test::kMockTime;
using test::PartText;
using test::SchemasOf;

constexpr std::uint64_t kIrp = 0xFFFF'A000'0000'0010;
constexpr std::uint64_t kFileObject = 0xFFFF'A000'0000'0020;
constexpr std::uint64_t kFileKey = 0xFFFF'A000'0000'0030;
constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'0040;
constexpr std::uint32_t kIssuingThread = 91;
constexpr std::uint32_t kCreateOptions = 0x01000060;
constexpr std::uint32_t kAttributes = 0x80;
constexpr std::uint32_t kShareAccess = 7;
constexpr std::uint64_t kByteOffset = 8192;
constexpr std::uint32_t kIoSize = 512;
constexpr std::uint32_t kDirectoryInfoClass = 37;
constexpr std::uint32_t kRenameInfoClass = 10;
constexpr std::uint32_t kStatusNotFound = 0xC0000034;
constexpr std::uint32_t kChildPid = 5000;
constexpr std::uint32_t kParentPid = 4000;
constexpr std::uint32_t kExitCode = 3;
constexpr std::uint32_t kThreadId = 5001;
constexpr std::uint64_t kImageBase = 0x7FF6'0000'0000;
constexpr std::uint64_t kImageSize = 0x20000;
constexpr std::uint32_t kDatagram = 1000;
constexpr std::uint16_t kPort80Wire = 0x5000;    // 80 in network order, read little-endian.
constexpr std::uint16_t kPort1234Wire = 0xD204;  // 1234.
constexpr std::uint32_t kPortBits = 16;
constexpr std::uint8_t kUnknownVersion = 9;
// Kernel-File and Kernel-Registry event ids.
constexpr std::uint16_t kNameCreate = 10;
constexpr std::uint16_t kNameDelete = 11;
constexpr std::uint16_t kCreate = 12;
constexpr std::uint16_t kClose = 14;
constexpr std::uint16_t kRead = 15;
constexpr std::uint16_t kWrite = 16;
constexpr std::uint16_t kDirEnum = 20;
constexpr std::uint16_t kOperationEnd = 24;
constexpr std::uint16_t kDeletePath = 26;
constexpr std::uint16_t kRenamePath = 27;
constexpr std::uint16_t kSetLinkPath = 28;
constexpr std::uint16_t kCreateNewFile = 30;
constexpr std::uint16_t kNameRundown = 36;
constexpr std::uint16_t kSetValue = 5;
constexpr std::uint16_t kKeyName = 22;
constexpr std::uint16_t kImageLoad = 5;
constexpr std::uint16_t kImageUnload = 6;
constexpr std::uint16_t kTcpSend4 = 10;
constexpr std::uint16_t kTcpSend6 = 26;
constexpr std::uint16_t kOtherId = 99;

[[nodiscard]] Result<std::optional<Draft>> Decode(const EventBuilder& built,
                                                  const native::EtwEvent& event) {
  etw::SchemaCache schemas = SchemasOf(built.layout());
  return test::DecodeWith(ManifestDecoders(), event, schemas);
}

[[nodiscard]] Draft Decoded(const EventBuilder& built, const native::EtwEvent& event) {
  const Result<std::optional<Draft>> decoded = Decode(built, event);
  EXPECT_TRUE(decoded.has_value()) << (decoded ? L"" : decoded.error().ToString());
  EXPECT_TRUE(decoded && decoded->has_value());
  return decoded && *decoded ? **decoded : Draft{};
}

// The fields every Kernel-File IRP event starts with.
[[nodiscard]] EventBuilder FileOperation() {
  EventBuilder built;
  built.Pointer(L"Irp", kIrp)
      .Pointer(L"FileObject", kFileObject)
      .Pointer(L"FileKey", kFileKey)
      .U32(L"IssuingThreadId", kIssuingThread);
  return built;
}

TEST(ManifestDecodersTest, AFileCreateCarriesItsIrpObjectOptionsAndPath) {
  EventBuilder built = FileOperation();
  built.U32(L"CreateOptions", kCreateOptions)
      .U32(L"CreateAttributes", kAttributes)
      .U32(L"ShareAccess", kShareAccess)
      .Utf16(L"FileName", u"\\Device\\HarddiskVolume9\\mock\\a.txt");
  const Draft draft = Decoded(built, built.Event(kKernelFileProvider, kCreate));
  const RawRecord& record = draft.record;
  EXPECT_EQ(record.source, Source::kFile);
  EXPECT_EQ(record.operation, Operation::kFileCreate);
  EXPECT_EQ(record.time, kMockTime);
  EXPECT_EQ(record.pid, kMockPid);
  EXPECT_EQ(record.tid, kIssuingThread);
  EXPECT_EQ(record.irp, kIrp);
  EXPECT_EQ(record.object, kFileObject);
  EXPECT_EQ(record.key, kFileKey);
  EXPECT_EQ(record.info, kCreateOptions);
  EXPECT_EQ(record.info2, kAttributes);
  EXPECT_EQ(record.value2, kShareAccess);
  EXPECT_EQ(PartText(draft, Part::kName), L"\\Device\\HarddiskVolume9\\mock\\a.txt");
}

TEST(ManifestDecodersTest, EachFileOperationIdMapsToItsOperation) {
  struct Case {
    std::uint16_t id;
    Operation operation;
  };
  constexpr std::array kCases{Case{.id = 13, .operation = Operation::kFileCleanup},
                              Case{.id = 14, .operation = Operation::kFileClose},
                              Case{.id = 17, .operation = Operation::kFileSetInformation},
                              Case{.id = 18, .operation = Operation::kFileSetDelete},
                              Case{.id = 19, .operation = Operation::kFileRename},
                              Case{.id = 21, .operation = Operation::kFileFlush},
                              Case{.id = 22, .operation = Operation::kFileQueryInformation},
                              Case{.id = 23, .operation = Operation::kFileFsctl},
                              Case{.id = 29, .operation = Operation::kFileRename},
                              Case{.id = 31, .operation = Operation::kFileSetSecurity},
                              Case{.id = 32, .operation = Operation::kFileQuerySecurity},
                              Case{.id = 33, .operation = Operation::kFileSetEa},
                              Case{.id = 34, .operation = Operation::kFileQueryEa}};
  for (const Case& c : kCases) {
    EventBuilder built = FileOperation();
    built.U32(L"InfoClass", 4);
    const Draft draft = Decoded(built, built.Event(kKernelFileProvider, c.id));
    EXPECT_EQ(draft.record.operation, c.operation) << c.id;
    EXPECT_EQ(draft.record.info, 4U) << c.id;
    EXPECT_EQ(draft.record.object, kFileObject) << c.id;
  }
}

TEST(ManifestDecodersTest, ReadsAndWritesCarryOffsetAndSize) {
  for (const std::uint16_t id : {kRead, kWrite}) {
    EventBuilder built = FileOperation();
    built.U64(L"ByteOffset", kByteOffset).U32(L"IOSize", kIoSize).U32(L"IOFlags", 0);
    const Draft draft = Decoded(built, built.Event(kKernelFileProvider, id));
    EXPECT_EQ(draft.record.operation, id == kRead ? Operation::kFileRead : Operation::kFileWrite);
    EXPECT_EQ(draft.record.value, kByteOffset);
    EXPECT_EQ(draft.record.size, kIoSize);
  }
}

TEST(ManifestDecodersTest, DirectoryEventsCarryTheirPatternAndPathEventsTheirTarget) {
  EventBuilder enumerate = FileOperation();
  enumerate.U32(L"InfoClass", kDirectoryInfoClass).Utf16(L"FileName", u"*.log");
  const Draft listed = Decoded(enumerate, enumerate.Event(kKernelFileProvider, kDirEnum));
  EXPECT_EQ(listed.record.operation, Operation::kFileDirEnum);
  EXPECT_EQ(PartText(listed, Part::kName), L"*.log");
  for (const std::uint16_t id : {kDeletePath, kRenamePath, kSetLinkPath}) {
    EventBuilder path = FileOperation();
    path.U32(L"InfoClass", kRenameInfoClass)
        .Utf16(L"FilePath", u"\\Device\\HarddiskVolume9\\mock\\b.txt");
    const Draft target = Decoded(path, path.Event(kKernelFileProvider, id));
    EXPECT_EQ(PartText(target, Part::kDetail), L"\\Device\\HarddiskVolume9\\mock\\b.txt") << id;
  }
}

TEST(ManifestDecodersTest, AnOperationEndCarriesItsIrpStatusAndInformation) {
  EventBuilder built;
  built.Pointer(L"Irp", kIrp).Pointer(L"ExtraInformation", 1).U32(L"Status", kStatusNotFound);
  const Draft draft = Decoded(built, built.Event(kKernelFileProvider, kOperationEnd));
  EXPECT_EQ(draft.record.operation, Operation::kFileOperationEnd);
  EXPECT_EQ(draft.record.irp, kIrp);
  EXPECT_EQ(draft.record.status, kStatusNotFound);
  EXPECT_NE(draft.record.flags & record_flag::kHasStatus, 0);
  EXPECT_EQ(draft.record.value, 1U);
}

TEST(ManifestDecodersTest, NameRecordsNameAFileKeyAndOtherShapesAreSkipped) {
  for (const std::uint16_t id : {kNameCreate, kNameDelete, kNameRundown}) {
    EventBuilder built;
    built.Pointer(L"FileKey", kFileKey).Utf16(L"FileName", u"\\Device\\HarddiskVolume9\\mock");
    const Draft draft = Decoded(built, built.Event(kKernelFileProvider, id));
    EXPECT_EQ(draft.record.operation,
              id == kNameDelete ? Operation::kFileNameDelete : Operation::kFileName);
    EXPECT_EQ(draft.record.key, kFileKey);
    EXPECT_EQ(PartText(draft, Part::kName), L"\\Device\\HarddiskVolume9\\mock");
  }
  EventBuilder create_new = FileOperation();
  const Result<std::optional<Draft>> skipped =
      Decode(create_new, create_new.Event(kKernelFileProvider, kCreateNewFile));
  ASSERT_TRUE(skipped.has_value());
  EXPECT_FALSE(skipped->has_value());
}

TEST(ManifestDecodersTest, RegistryOpensCarryBaseAndRelativeNamesAndValueEventsTheValue) {
  EventBuilder open;
  open.Pointer(L"BaseObject", kKeyObject + 1)
      .Pointer(L"KeyObject", kKeyObject)
      .U32(L"Status", 0)
      .U32(L"Disposition", 2)
      .Utf16(L"BaseName", u"\\REGISTRY\\USER\\mock")
      .Utf16(L"RelativeName", u"Software\\MockKey");
  const Draft opened = Decoded(open, open.Event(kKernelRegistryProvider, 1));
  EXPECT_EQ(opened.record.operation, Operation::kRegCreateKey);
  EXPECT_EQ(opened.record.object, kKeyObject);
  EXPECT_EQ(opened.record.key, kKeyObject + 1);
  EXPECT_EQ(opened.record.info, 2U);
  EXPECT_NE(opened.record.flags & record_flag::kHasStatus, 0);
  EXPECT_EQ(PartText(opened, Part::kName), L"Software\\MockKey");
  EXPECT_EQ(PartText(opened, Part::kDetail), L"\\REGISTRY\\USER\\mock");

  EventBuilder set;
  set.Pointer(L"KeyObject", kKeyObject)
      .U32(L"Status", 0)
      .U32(L"Type", 4)
      .U32(L"DataSize", 4)
      .Utf16(L"KeyName", u"")
      .Utf16(L"ValueName", u"MockValue");
  const Draft value = Decoded(set, set.Event(kKernelRegistryProvider, kSetValue));
  EXPECT_EQ(value.record.operation, Operation::kRegSetValue);
  EXPECT_EQ(value.record.info, 4U);
  EXPECT_EQ(value.record.size, 4U);
  EXPECT_EQ(PartText(value, Part::kDetail), L"MockValue");
}

TEST(ManifestDecodersTest, EachRegistryIdMapsToItsOperation) {
  constexpr std::array kOperations{
      Operation::kRegCreateKey,          Operation::kRegOpenKey,       Operation::kRegDeleteKey,
      Operation::kRegQueryKey,           Operation::kRegSetValue,      Operation::kRegDeleteValue,
      Operation::kRegQueryValue,         Operation::kRegEnumKey,       Operation::kRegEnumValue,
      Operation::kRegQueryMultipleValue, Operation::kRegSetInfoKey,    Operation::kRegFlushKey,
      Operation::kRegCloseKey,           Operation::kRegQuerySecurity, Operation::kRegSetSecurity};
  for (std::size_t index = 0; index < kOperations.size(); ++index) {
    const auto id = static_cast<std::uint16_t>(index + 1);
    EventBuilder built;
    built.Pointer(L"KeyObject", kKeyObject).U32(L"Status", 0).U32(L"InfoClass", 2);
    const Draft draft = Decoded(built, built.Event(kKernelRegistryProvider, id));
    EXPECT_EQ(draft.record.operation, kOperations.at(index)) << id;
  }
}

TEST(ManifestDecodersTest, KeyNameRecordsNameAKeyHandle) {
  EventBuilder built;
  built.Pointer(L"KeyHandle", kKeyObject).Utf16(L"KeyName", u"\\REGISTRY\\MACHINE\\MOCK");
  const Draft draft = Decoded(built, built.Event(kKernelRegistryProvider, kKeyName));
  EXPECT_EQ(draft.record.operation, Operation::kRegKeyName);
  EXPECT_EQ(draft.record.object, kKeyObject);
  EXPECT_EQ(PartText(draft, Part::kName), L"\\REGISTRY\\MACHINE\\MOCK");
}

TEST(ManifestDecodersTest, ProcessEventsTakeThePayloadsProcess) {
  EventBuilder start;
  start.U32(L"ProcessID", kChildPid)
      .U64(L"CreateTime", 1)
      .U32(L"ParentProcessID", kParentPid)
      .U32(L"SessionID", 1)
      .Utf16(L"ImageName", u"\\Device\\HarddiskVolume9\\mock\\mock.exe");
  const Draft started = Decoded(start, start.Event(kKernelProcessProvider, 1));
  EXPECT_EQ(started.record.operation, Operation::kProcessStart);
  EXPECT_EQ(started.record.pid, kChildPid);
  EXPECT_EQ(started.record.info2, kParentPid);
  EXPECT_EQ(started.record.value, 1U) << "the create time";
  EXPECT_EQ(started.record.tid, kMockTid);
  EXPECT_EQ(PartText(started, Part::kName), L"\\Device\\HarddiskVolume9\\mock\\mock.exe");

  EventBuilder stop;
  stop.U32(L"ProcessID", kChildPid).U32(L"ExitCode", kExitCode);
  EXPECT_EQ(Decoded(stop, stop.Event(kKernelProcessProvider, 2)).record.info2, kExitCode);

  for (const std::uint16_t id : {std::uint16_t{3}, std::uint16_t{4}}) {
    EventBuilder thread;
    thread.U32(L"ProcessID", kChildPid).U32(L"ThreadID", kThreadId);
    const Draft threaded = Decoded(thread, thread.Event(kKernelProcessProvider, id));
    EXPECT_EQ(threaded.record.operation,
              id == 3 ? Operation::kThreadStart : Operation::kThreadStop);
    EXPECT_EQ(threaded.record.value, kThreadId);
  }

  EventBuilder image;
  image.Pointer(L"ImageBase", kImageBase)
      .Pointer(L"ImageSize", kImageSize)
      .U32(L"ProcessID", kChildPid)
      .Utf16(L"ImageName", u"\\Device\\HarddiskVolume9\\mock\\mock.dll");
  const Draft loaded = Decoded(image, image.Event(kKernelProcessProvider, kImageLoad));
  EXPECT_EQ(loaded.record.operation, Operation::kImageLoad);
  EXPECT_EQ(loaded.record.key, kImageBase);
  EXPECT_EQ(loaded.record.value, kImageSize);
  const Draft unloaded = Decoded(image, image.Event(kKernelProcessProvider, kImageUnload));
  EXPECT_EQ(unloaded.record.operation, Operation::kImageUnload);
  EXPECT_EQ(unloaded.record.key, kImageBase);
}

TEST(ManifestDecodersTest, NetworkEventsCarryAddressesAndPortsInHostOrder) {
  constexpr std::array<std::uint8_t, 4> kLocal{127, 0, 0, 1};
  constexpr std::array<std::uint8_t, 4> kRemote{127, 0, 0, 2};
  EventBuilder built;
  built.U32(L"PID", kChildPid)
      .U32(L"size", kDatagram)
      .Binary(L"daddr", kRemote)
      .Binary(L"saddr", kLocal)
      .U16(L"dport", kPort80Wire)
      .U16(L"sport", kPort1234Wire);
  const Draft draft = Decoded(built, built.Event(etw::kKernelNetworkProvider, kTcpSend4));
  EXPECT_EQ(draft.record.operation, Operation::kTcpSend);
  EXPECT_EQ(draft.record.pid, kChildPid);
  EXPECT_EQ(draft.record.size, kDatagram);
  EXPECT_EQ(draft.record.info, (1234U << kPortBits) | 80U);
  EXPECT_EQ(draft.parts.at(PartIndex(Part::kName)).size(), 4U);
  EXPECT_EQ(draft.record.flags & record_flag::kIpv6, 0);

  constexpr std::array<std::uint8_t, 4> kShort{1, 2, 3, 4};
  EventBuilder ipv6;  // Id 26 declares IPv6: 4-byte addresses are refused.
  ipv6.U32(L"PID", 1)
      .U32(L"size", 1)
      .Binary(L"daddr", kShort)
      .Binary(L"saddr", kShort)
      .U16(L"dport", 1)
      .U16(L"sport", 1);
  EXPECT_FALSE(Decode(ipv6, ipv6.Event(etw::kKernelNetworkProvider, kTcpSend6)).has_value());
}

TEST(ManifestDecodersTest, CutPayloadsMissingFieldsAndUnknownVersionsFail) {
  EventBuilder cut = FileOperation();
  cut.U32(L"CreateOptions", 0).Utf16(L"FileName", u"\\mock").Cut(3);
  EXPECT_FALSE(Decode(cut, cut.Event(kKernelFileProvider, kCreate)).has_value());

  EventBuilder missing;
  missing.Pointer(L"FileObject", kFileObject);  // No Irp.
  EXPECT_FALSE(Decode(missing, missing.Event(kKernelFileProvider, kClose)).has_value());

  EventBuilder unknown = FileOperation();
  native::EtwEvent unknown_version = unknown.Event(kKernelFileProvider, kClose);
  unknown_version.version = kUnknownVersion;
  etw::SchemaCache none = SchemasOf(std::nullopt);
  EXPECT_FALSE(test::DecodeWith(ManifestDecoders(), unknown_version, none).has_value());
}

// Events of ids the manifest does not have, as many as there are, take no place of a real one.
TEST(ManifestDecodersTest, UnknownEventsLeaveTheKnownOnesTheirLayouts) {
  constexpr std::uint32_t kErrorNotFound = 1168;
  constexpr std::uint16_t kFirstUnknown = 1000;
  constexpr std::uint16_t kUnknown = 5000;
  EventBuilder built = FileOperation();
  const native::EtwLayout& layout = built.layout();
  etw::SchemaCache schemas([&layout](const native::EtwEvent& event) -> Result<native::EtwLayout> {
    if (event.id >= kFirstUnknown) {
      return std::unexpected(Error::Win32(kErrorNotFound, L"mock lookup"));
    }
    return layout;
  });
  for (std::uint16_t i = 0; i < kUnknown; ++i) {
    for (const native::Guid& provider : {kKernelFileProvider, kKernelRegistryProvider}) {
      const auto id = static_cast<std::uint16_t>(kFirstUnknown + i);
      ASSERT_FALSE(test::DecodeWith(ManifestDecoders(), built.Event(provider, id), schemas));
    }
  }
  const Result<std::optional<Draft>> known =
      test::DecodeWith(ManifestDecoders(), built.Event(kKernelFileProvider, kClose), schemas);
  ASSERT_TRUE(known) << known.error().ToString();
  EXPECT_TRUE(known->has_value());
}

TEST(ManifestDecodersTest, OtherProvidersAndIdsDecodeToNothingWithoutALookup) {
  int lookups = 0;
  etw::SchemaCache counting([&lookups](const native::EtwEvent&) -> Result<native::EtwLayout> {
    ++lookups;
    return native::EtwLayout{};
  });
  EventBuilder built;
  const Result<std::optional<Draft>> other_process =
      test::DecodeWith(ManifestDecoders(), built.Event(kKernelProcessProvider, kOtherId), counting);
  ASSERT_TRUE(other_process.has_value());
  EXPECT_FALSE(other_process->has_value());
  const Result<std::optional<Draft>> other_network = test::DecodeWith(
      ManifestDecoders(), built.Event(etw::kKernelNetworkProvider, kOtherId), counting);
  ASSERT_TRUE(other_network.has_value());
  EXPECT_FALSE(other_network->has_value());
  EXPECT_EQ(lookups, 0);
}

TEST(ManifestDecodersTest, TheEventOfAUserStackIsAUserPartWithoutALookup) {
  constexpr std::uint16_t kUserStack = 18;
  constexpr std::uint64_t kMatch = 0x2B242BA;
  EventBuilder built;
  etw::SchemaCache none = SchemasOf(std::nullopt);
  native::EtwEvent event = built.Event(kKernelEventTracingProvider, kUserStack);
  event.stack_match = kMatch;
  const Result<std::optional<Draft>> part = test::DecodeWith(ManifestDecoders(), event, none);
  ASSERT_TRUE(part.has_value() && part->has_value());
  const RawRecord record = part->value_or(Draft{}).record;
  EXPECT_EQ(record.operation, Operation::kUserStack);
  EXPECT_EQ(record.source, Source::kEventTracing);
  EXPECT_EQ(record.time, test::kMockTime);

  native::EtwEvent whole = event;
  whole.stack_match = 0;
  native::EtwEvent other = event;
  other.id = kUserStack + 1;
  for (const native::EtwEvent& unread : {whole, other}) {
    const Result<std::optional<Draft>> nothing = test::DecodeWith(ManifestDecoders(), unread, none);
    ASSERT_TRUE(nothing.has_value());
    EXPECT_FALSE(nothing->has_value());
  }
}

// Kernel-File 10, 11, 24, 26 to 28 and 30 name files or complete operations.
TEST(ManifestDecodersTest, OnlyTheEventsThatMakeARowAskForAStack) {
  EXPECT_EQ(FileStackEvents(), (std::vector<std::uint16_t>{12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
                                                           22, 23, 25, 29, 31, 32, 33, 34}));
  EXPECT_EQ(RegistryStackEvents(),
            (std::vector<std::uint16_t>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}));
  constexpr std::size_t kMostIds = 64;  // MAX_EVENT_FILTER_EVENT_ID_COUNT.
  EXPECT_LE(FileStackEvents().size(), kMostIds);
}

}  // namespace
}  // namespace qi::capture
