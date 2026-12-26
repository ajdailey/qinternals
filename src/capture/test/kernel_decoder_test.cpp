// The system-logger decoder over synthetic classic events, keyed by opcode: FileIo names (by
// schema and by the fixed layout when the schema is missing), view maps in both forms, create and
// other initiations, key control block names and operations and process events; cut payloads and
// missing schemas are decode failures.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/schema_cache.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

using test::EventBuilder;
using test::kMockPid;
using test::PartText;
using test::SchemasOf;

constexpr std::uint64_t kFileObject = 0xFFFF'A000'0000'0020;
constexpr std::uint64_t kFileKey = 0xFFFF'A000'0000'0030;
constexpr std::uint64_t kKcb = 0xFFFF'C000'0000'0050;
constexpr std::uint64_t kViewBase = 0x7FFE'0000;
constexpr std::uint64_t kViewSize = 0x1'0000;
constexpr std::uint64_t kByteOffset = 0x2000;
constexpr std::size_t kLongForm = 44;
constexpr std::size_t kShortForm = 36;
constexpr std::uint32_t kThread = 88;
constexpr std::uint32_t kCreateOptions = 0x60;
constexpr std::uint32_t kAttributes = 0x20;
constexpr std::uint64_t kProcessKey = 0xFFFF'D000'0000'0000;
constexpr std::uint32_t kChildPid = 5000;
constexpr std::uint32_t kParentPid = 4000;
constexpr std::uint32_t kStillActive = 259;
constexpr std::uint8_t kOtherRegistryOpcode = 26;
constexpr std::string_view kImage = "mock.exe";

[[nodiscard]] Result<std::optional<Draft>> Decode(const EventBuilder& built,
                                                  const native::EtwEvent& event,
                                                  bool schema = true) {
  etw::SchemaCache schemas =
      SchemasOf(schema ? std::optional<native::EtwLayout>(built.layout()) : std::nullopt);
  return test::DecodeWith(KernelDecoders(), event, schemas);
}

[[nodiscard]] Draft Decoded(const EventBuilder& built, const native::EtwEvent& event,
                            bool schema = true) {
  const Result<std::optional<Draft>> decoded = Decode(built, event, schema);
  EXPECT_TRUE(decoded.has_value()) << (decoded ? L"" : decoded.error().ToString());
  EXPECT_TRUE(decoded && decoded->has_value());
  return decoded && *decoded ? **decoded : Draft{};
}

// A map event's payload: four pointers, the byte offset in the longer form, the PID.
[[nodiscard]] EventBuilder MapPayload(bool with_offset, std::uint32_t pid) {
  EventBuilder built;
  built.Pointer(L"ViewBase", kViewBase)
      .Pointer(L"FileKey", kFileKey)
      .Pointer(L"MiscInfo", 0)
      .Pointer(L"ViewSize", kViewSize);
  if (with_offset) {
    built.U64(L"ByteOffset", kByteOffset);
  }
  built.U32(L"ProcessId", pid);
  return built;
}

TEST(KernelDecoderTest, MapEventsDecodeFromTheirFixedLayoutInBothForms) {
  for (const bool with_offset : {true, false}) {
    const EventBuilder built = MapPayload(with_offset, 4);
    ASSERT_EQ(built.payload().size(), with_offset ? kLongForm : kShortForm);
    const Draft draft =
        Decoded(built, built.Classic(etw::kFileIoClass, etw::file_io::kMapFile), false);
    EXPECT_EQ(draft.record.operation, Operation::kMapFile);
    EXPECT_EQ(draft.record.pid, 4U);
    EXPECT_EQ(draft.record.object, kViewBase);
    EXPECT_EQ(draft.record.key, kFileKey);
    EXPECT_EQ(draft.record.value, kViewSize);
    EXPECT_EQ(draft.record.value2, with_offset ? kByteOffset : 0U);
  }
  const EventBuilder rundown = MapPayload(true, 0);  // PID 0: the header's.
  const Draft draft = Decoded(
      rundown, rundown.Classic(etw::kFileIoClass, etw::file_io::kMapFileRundownStart), false);
  EXPECT_EQ(draft.record.operation, Operation::kMapFileRundown);
  EXPECT_EQ(draft.record.pid, kMockPid);
  const EventBuilder unmap = MapPayload(true, 4);
  EXPECT_EQ(Decoded(unmap, unmap.Classic(etw::kFileIoClass, etw::file_io::kUnmapFile), false)
                .record.operation,
            Operation::kUnmapFile);
}

TEST(KernelDecoderTest, AMapEventOfAnyOtherSizeFails) {
  EventBuilder built = MapPayload(true, 4);
  built.Cut(1);
  EXPECT_FALSE(
      Decode(built, built.Classic(etw::kFileIoClass, etw::file_io::kMapFile), false).has_value());
}

TEST(KernelDecoderTest, NameEventsDecodeBySchemaAndByTheFixedLayout) {
  for (const std::uint8_t opcode : {etw::file_io::kName, etw::file_io::kFileCreate,
                                    etw::file_io::kFileRundown, etw::file_io::kFileDelete}) {
    for (const bool schema : {true, false}) {
      EventBuilder built;
      built.Pointer(L"FileObject", kFileObject)
          .Utf16(L"FileName", u"\\Device\\HarddiskVolume9\\mock\\v.dat");
      const Draft draft = Decoded(built, built.Classic(etw::kFileIoClass, opcode), schema);
      EXPECT_EQ(draft.record.operation, opcode == etw::file_io::kFileDelete
                                            ? Operation::kKernelFileNameDelete
                                            : Operation::kKernelFileName);
      EXPECT_EQ(draft.record.object, kFileObject);
      EXPECT_EQ(PartText(draft, Part::kName), L"\\Device\\HarddiskVolume9\\mock\\v.dat");
    }
  }
  EventBuilder unterminated;
  unterminated.Pointer(L"FileObject", kFileObject).Utf16(L"FileName", u"\\mock").Cut(2);
  EXPECT_EQ(PartText(Decoded(unterminated,
                             unterminated.Classic(etw::kFileIoClass, etw::file_io::kName), false),
                     Part::kName),
            L"\\mock");
  EventBuilder nameless;
  nameless.Pointer(L"FileObject", kFileObject);
  EXPECT_FALSE(Decode(nameless, nameless.Classic(etw::kFileIoClass, etw::file_io::kName), false)
                   .has_value());
}

TEST(KernelDecoderTest, InitiationsTieTheFileObjectToItsKey) {
  EventBuilder create;
  create.Pointer(L"IrpPtr", 1)
      .Pointer(L"FileObject", kFileObject)
      .U32(L"TTID", kThread)
      .U32(L"CreateOptions", kCreateOptions)
      .U32(L"FileAttributes", kAttributes)
      .U32(L"ShareAccess", 3)
      .Utf16(L"OpenPath", u"\\Device\\HarddiskVolume9\\mock\\c.txt");
  const Draft created = Decoded(create, create.Classic(etw::kFileIoClass, etw::file_io::kCreate));
  EXPECT_EQ(created.record.operation, Operation::kKernelFileCreate);
  EXPECT_EQ(created.record.tid, kThread);
  EXPECT_EQ(created.record.object, kFileObject);
  EXPECT_EQ(PartText(created, Part::kName), L"\\Device\\HarddiskVolume9\\mock\\c.txt");

  for (std::uint8_t opcode = etw::file_io::kFirstOperation; opcode <= etw::file_io::kLastOperation;
       ++opcode) {
    EventBuilder operation;
    operation.U64(L"Offset", 0)
        .Pointer(L"IrpPtr", 1)
        .Pointer(L"FileObject", kFileObject)
        .Pointer(L"FileKey", kFileKey)
        .U32(L"TTID", kThread);
    const Draft draft = Decoded(operation, operation.Classic(etw::kFileIoClass, opcode));
    EXPECT_EQ(draft.record.operation, Operation::kKernelFileOperation);
    EXPECT_EQ(draft.record.key, kFileKey);
    EXPECT_EQ(draft.record.info, opcode);
  }
}

// A filter's callback is a record for a volume query and device I/O control only.
TEST(KernelDecoderTest, AFilterCallbackDecodesForTheShownMajorFunctionsOnly) {
  constexpr std::uint64_t kRoutine = 0xFFFF'F800'1234'0000;
  constexpr std::uint64_t kIrp = 0xFFFF'A000'0000'0010;
  constexpr std::uint32_t kLastMajor = 0x1B;
  std::vector<std::uint32_t> shown;
  for (std::uint32_t major = 0; major <= kLastMajor; ++major) {
    EventBuilder built;
    built.Pointer(L"RoutineAddr", kRoutine)
        .Pointer(L"FileObject", kFileObject)
        .Pointer(L"FileContext", kFileKey)
        .Pointer(L"IrpPtr", kIrp)
        .Pointer(L"CallbackDataPtr", 1)
        .U32(L"MajorFunction", major);
    const Result<std::optional<Draft>> decoded =
        Decode(built, built.Classic(etw::kFileIoClass, etw::file_io::kFilterPreOperation));
    ASSERT_TRUE(decoded.has_value()) << major;
    if (*decoded) {
      const RawRecord& record = (*decoded)->record;
      EXPECT_EQ(record.operation, Operation::kFilterOperation);
      EXPECT_EQ(record.info, major);
      EXPECT_EQ(record.irp, kIrp);
      EXPECT_EQ(record.object, kFileObject);
      EXPECT_EQ(record.key, kFileKey);
      EXPECT_EQ(record.value, kRoutine);
      shown.push_back(major);
    }
  }
  EXPECT_EQ(shown, (std::vector<std::uint32_t>{
                       irp_major::kQueryVolumeInformation, irp_major::kSetVolumeInformation,
                       irp_major::kDeviceControl, irp_major::kInternalDeviceControl}));
}

TEST(KernelDecoderTest, KcbEventsNameAKeyControlBlock) {
  for (const std::uint8_t opcode :
       {etw::registry_op::kKcbCreate, etw::registry_op::kKcbDelete,
        etw::registry_op::kKcbRundownBegin, etw::registry_op::kKcbRundownEnd}) {
    EventBuilder built;
    built.U64(L"InitialTime", 0)
        .U32(L"Status", 0)
        .U32(L"Index", 0)
        .Pointer(L"KeyHandle", kKcb)
        .Utf16(L"KeyName", u"\\REGISTRY\\MACHINE\\MOCK");
    const Draft draft = Decoded(built, built.Classic(etw::kRegistryClass, opcode));
    EXPECT_EQ(draft.record.operation, opcode == etw::registry_op::kKcbDelete
                                          ? Operation::kKcbNameDelete
                                          : Operation::kKcbName);
    EXPECT_EQ(draft.record.object, kKcb);
    EXPECT_EQ(PartText(draft, Part::kName), L"\\REGISTRY\\MACHINE\\MOCK");
  }
  EventBuilder other;
  other.U32(L"Status", 0);
  const Result<std::optional<Draft>> skipped =
      Decode(other, other.Classic(etw::kRegistryClass, kOtherRegistryOpcode));
  ASSERT_TRUE(skipped.has_value());
  EXPECT_FALSE(skipped->has_value());
}

TEST(KernelDecoderTest, AnOperationOnAKeyCarriesItsControlBlock) {
  for (const std::uint8_t opcode : {etw::registry_op::kCreate, etw::registry_op::kFlush,
                                    etw::registry_op::kClose, etw::registry_op::kQuerySecurity}) {
    EventBuilder built;
    built.U64(L"InitialTime", 0)
        .U32(L"Status", 0)
        .U32(L"Index", 0)
        .Pointer(L"KeyHandle", kKcb)
        .Utf16(L"KeyName", u"");
    const Draft draft = Decoded(built, built.Classic(etw::kRegistryClass, opcode));
    EXPECT_EQ(draft.record.operation, Operation::kKcbOperation);
    EXPECT_EQ(draft.record.object, kKcb);
    EXPECT_EQ(draft.record.info, opcode);
    EXPECT_FALSE(MakesRow(draft.record.operation));
  }
}

TEST(KernelDecoderTest, ProcessEventsCarryTheCommandLineAndAnAnsiImageName) {
  for (const std::uint8_t opcode :
       {etw::process_op::kStart, etw::process_op::kRundownStart, etw::process_op::kEnd}) {
    EventBuilder built;
    built.Pointer(L"UniqueProcessKey", kProcessKey)
        .U32(L"ProcessId", kChildPid)
        .U32(L"ParentId", kParentPid)
        .U32(L"SessionId", 1)
        .U32(L"ExitStatus", kStillActive)
        .Ansi(L"ImageFileName", kImage)
        .Utf16(L"CommandLine", u"mock.exe --flagword");
    const Draft draft = Decoded(built, built.Classic(etw::kProcessClass, opcode));
    EXPECT_EQ(draft.record.pid, kChildPid);
    EXPECT_EQ(draft.record.info2, kParentPid);
    EXPECT_EQ(draft.record.value, kStillActive);
    EXPECT_NE(draft.record.flags & record_flag::kAnsiName, 0);
    EXPECT_EQ(draft.parts.at(PartIndex(Part::kName)).size(), kImage.size());
    EXPECT_EQ(PartText(draft, Part::kDetail), L"mock.exe --flagword");
  }
}

// The images that were loaded at the start and each later load and unload. The layout is fixed, so
// no schema is asked for.
TEST(KernelDecoderTest, TheImageRundownTheLoadsAndTheUnloadsAreRead) {
  EventBuilder built;
  built.Pointer(L"ImageBase", kViewBase)
      .Pointer(L"ImageSize", kViewSize)
      .U32(L"ProcessId", kChildPid)
      .U32(L"ImageCheckSum", 0)
      .U32(L"TimeDateStamp", 0)
      .U32(L"Reserved0", 0)
      .Pointer(L"DefaultBase", kViewBase)
      .Pointer(L"Reserved1", 0)
      .Pointer(L"Reserved2", 0)
      .Utf16(L"FileName", u"\\Device\\Mock\\a.dll");
  for (const auto& [opcode, operation] :
       {std::pair(etw::image_op::kRundownStart, Operation::kKernelImageRundown),
        std::pair(etw::image_op::kLoad, Operation::kKernelImageLoad),
        std::pair(etw::image_op::kUnload, Operation::kKernelImageUnload)}) {
    const Draft draft = Decoded(built, built.Classic(etw::kImageClass, opcode), false);
    EXPECT_EQ(draft.record.source, Source::kKernelImage);
    EXPECT_EQ(draft.record.operation, operation);
    EXPECT_EQ(draft.record.pid, kChildPid);
    EXPECT_EQ(draft.record.key, kViewBase);
    EXPECT_EQ(draft.record.value, kViewSize);
    EXPECT_EQ(PartText(draft, Part::kName), L"\\Device\\Mock\\a.dll");
  }
  constexpr std::array<std::uint8_t, 2> kOthers{4, 1};  // The end rundown, and none.
  for (const std::uint8_t opcode : kOthers) {
    const Result<std::optional<Draft>> other =
        Decode(built, built.Classic(etw::kImageClass, opcode));
    EXPECT_TRUE(other.has_value() && !other->has_value()) << int{opcode};
  }
  native::EtwEvent cut = built.Classic(etw::kImageClass, etw::image_op::kRundownStart);
  cut.payload = cut.payload.first(sizeof(std::uint64_t));
  EXPECT_FALSE(Decode(built, cut).has_value());
}

TEST(KernelDecoderTest, AClassicEventWithoutASchemaFails) {
  EventBuilder built;
  built.U32(L"ProcessId", kChildPid).Ansi(L"ImageFileName", kImage);
  EXPECT_FALSE(
      Decode(built, built.Classic(etw::kProcessClass, etw::process_op::kStart), false).has_value());
}

}  // namespace
}  // namespace qi::capture
