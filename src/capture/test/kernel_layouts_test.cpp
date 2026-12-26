// The system-logger decoder over the built-in classic layouts: payloads as Windows lays them out,
// for both pointer sizes, with a lookup that fails the test when called.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

using test::EventBuilder;
using test::PartText;

// Within 32 bits, for both pointer sizes.
constexpr std::uint64_t kIrp = 0xA000'0010;
constexpr std::uint64_t kFileObject = 0xA000'0020;
constexpr std::uint64_t kFileKey = 0xA000'0030;
constexpr std::uint64_t kExtra = 0xA000'0040;
constexpr std::uint64_t kKcb = 0xC000'0050;
constexpr std::uint64_t kProcessKey = 0xD000'0060;
constexpr std::uint32_t kThread = 88;
constexpr std::uint32_t kChildPid = 5000;
constexpr std::uint32_t kParentPid = 4000;
constexpr std::uint32_t kStatus = 0x40000001;
constexpr std::array<std::size_t, 2> kPointerSizes{sizeof(std::uint64_t), sizeof(std::uint32_t)};

struct Kind {
  native::Guid provider{};
  std::uint8_t version = 0;
};
constexpr Kind kNames{.provider = etw::kFileIoClass, .version = 2};
constexpr Kind kFileIo{.provider = etw::kFileIoClass, .version = 3};
constexpr Kind kRegistry{.provider = etw::kRegistryClass, .version = 2};
constexpr Kind kProcess{.provider = etw::kProcessClass, .version = 4};

[[nodiscard]] Draft Decoded(const EventBuilder& built, const Kind& kind, std::uint8_t opcode) {
  etw::SchemaCache schemas([](const native::EtwEvent& event) -> Result<native::EtwLayout> {
    ADD_FAILURE() << "a lookup for opcode " << int{event.opcode};
    return std::unexpected(Error::Win32(test::kErrorNotFound, L"no lookup"));
  });
  native::EtwEvent event = built.Classic(kind.provider, opcode);
  event.version = kind.version;
  const Result<std::optional<Draft>> decoded = test::DecodeWith(KernelDecoders(), event, schemas);
  EXPECT_TRUE(decoded.has_value()) << (decoded ? L"" : decoded.error().ToString());
  EXPECT_TRUE(decoded && decoded->has_value()) << int{opcode};
  return decoded && *decoded ? **decoded : Draft{};
}

TEST(KernelLayoutsTest, FileNames) {
  for (const std::size_t pointer : kPointerSizes) {
    EventBuilder built(pointer);
    built.Pointer(L"FileObject", kFileObject).Utf16(L"FileName", u"\\Device\\Mock\\v.dat");
    for (const std::uint8_t opcode : {etw::file_io::kName, etw::file_io::kFileCreate,
                                      etw::file_io::kFileDelete, etw::file_io::kFileRundown}) {
      const Draft draft = Decoded(built, kNames, opcode);
      EXPECT_EQ(draft.record.object, kFileObject);
      EXPECT_EQ(PartText(draft, Part::kName), L"\\Device\\Mock\\v.dat");
    }
  }
}

TEST(KernelLayoutsTest, FileCreate) {
  constexpr std::uint32_t kOptions = 0x60;
  constexpr std::uint32_t kAttributes = 0x20;
  for (const std::size_t pointer : kPointerSizes) {
    EventBuilder built(pointer);
    built.Pointer(L"IrpPtr", kIrp)
        .Pointer(L"FileObject", kFileObject)
        .U32(L"TTID", kThread)
        .U32(L"CreateOptions", kOptions)
        .U32(L"FileAttributes", kAttributes)
        .U32(L"ShareAccess", 3)
        .Utf16(L"OpenPath", u"\\Device\\Mock\\c.txt");
    const Draft draft = Decoded(built, kFileIo, etw::file_io::kCreate);
    EXPECT_EQ(draft.record.irp, kIrp);
    EXPECT_EQ(draft.record.object, kFileObject);
    EXPECT_EQ(draft.record.tid, kThread);
    EXPECT_EQ(draft.record.info, kOptions);
    EXPECT_EQ(draft.record.info2, kAttributes);
    EXPECT_EQ(draft.record.value2, 3U);
    EXPECT_EQ(PartText(draft, Part::kName), L"\\Device\\Mock\\c.txt");
  }
}

// Every operation but the end (76), whose event has no file object.
TEST(KernelLayoutsTest, FileOperations) {
  const auto build = [](std::uint8_t opcode, std::size_t pointer) {
    constexpr std::uint8_t kRead = 67;
    constexpr std::uint8_t kWrite = 68;
    constexpr std::uint8_t kEnumerate = 72;
    constexpr std::uint8_t kNotify = 77;
    constexpr std::uint8_t kFlush = 73;
    const bool transfer = opcode == kRead || opcode == kWrite;
    const bool directory = opcode == kEnumerate || opcode == kNotify;
    const bool simple = opcode <= etw::file_io::kFirstOperation + 1 || opcode == kFlush;
    EventBuilder built(pointer);
    if (transfer) {
      built.U64(L"Offset", 1);
    }
    built.Pointer(L"IrpPtr", kIrp)
        .Pointer(L"FileObject", kFileObject)
        .Pointer(L"FileKey", kFileKey);
    if (!transfer && !directory && !simple) {
      built.Pointer(L"ExtraInfo", kExtra);
    }
    built.U32(L"TTID", kThread);
    if (transfer) {
      built.U32(L"IoSize", 2).U32(L"IoFlags", 3);
    } else if (directory) {
      built.U32(L"Length", 2).U32(L"InfoClass", 3).U32(L"FileIndex", 4).Utf16(L"FileName", u"*");
    } else if (!simple) {
      built.U32(L"InfoClass", 3);
    }
    return built;
  };
  constexpr std::uint8_t kOperationEnd = 76;
  for (const std::size_t pointer : kPointerSizes) {
    for (std::uint8_t opcode = etw::file_io::kFirstOperation;
         opcode <= etw::file_io::kLastOperation; ++opcode) {
      if (opcode == kOperationEnd) {
        continue;
      }
      const EventBuilder built = build(opcode, pointer);
      const Draft draft = Decoded(built, kFileIo, opcode);
      EXPECT_EQ(draft.record.irp, kIrp) << int{opcode};
      EXPECT_EQ(draft.record.object, kFileObject) << int{opcode};
      EXPECT_EQ(draft.record.key, kFileKey) << int{opcode};
      EXPECT_EQ(draft.record.tid, kThread) << int{opcode};
      EXPECT_EQ(draft.record.info, opcode);
    }
  }
}

TEST(KernelLayoutsTest, FilterCallback) {
  for (const std::size_t pointer : kPointerSizes) {
    EventBuilder built(pointer);
    built.Pointer(L"RoutineAddr", kExtra)
        .Pointer(L"FileObject", kFileObject)
        .Pointer(L"FileContext", kFileKey)
        .Pointer(L"IrpPtr", kIrp)
        .Pointer(L"CallbackDataPtr", 1)
        .U32(L"MajorFunction", irp_major::kDeviceControl);
    const Draft draft = Decoded(built, kFileIo, etw::file_io::kFilterPreOperation);
    EXPECT_EQ(draft.record.info, irp_major::kDeviceControl);
    EXPECT_EQ(draft.record.irp, kIrp);
    EXPECT_EQ(draft.record.object, kFileObject);
    EXPECT_EQ(draft.record.key, kFileKey);
    EXPECT_EQ(draft.record.value, kExtra);
  }
}

TEST(KernelLayoutsTest, KeyControlBlocks) {
  for (const std::size_t pointer : kPointerSizes) {
    EventBuilder built(pointer);
    built.U64(L"InitialTime", 1)
        .U32(L"Status", kStatus)
        .U32(L"Index", 2)
        .Pointer(L"KeyHandle", kKcb)
        .Utf16(L"KeyName", u"\\REGISTRY\\MACHINE\\MOCK");
    for (const std::uint8_t opcode :
         {etw::registry_op::kKcbCreate, etw::registry_op::kKcbDelete,
          etw::registry_op::kKcbRundownBegin, etw::registry_op::kKcbRundownEnd}) {
      const Draft draft = Decoded(built, kRegistry, opcode);
      EXPECT_EQ(draft.record.object, kKcb);
      EXPECT_EQ(draft.record.status, kStatus);
      EXPECT_EQ(PartText(draft, Part::kName), L"\\REGISTRY\\MACHINE\\MOCK");
    }
  }
}

TEST(KernelLayoutsTest, Processes) {
  // S-1-5-18: revision, one sub-authority, authority 5, then 18.
  constexpr std::array<std::byte, 12> kSid{std::byte{1},  std::byte{1}, std::byte{0}, std::byte{0},
                                           std::byte{0},  std::byte{0}, std::byte{0}, std::byte{5},
                                           std::byte{18}, std::byte{0}, std::byte{0}, std::byte{0}};
  constexpr std::uint32_t kStillActive = 259;
  constexpr std::string_view kImage = "mock.exe";
  for (const std::size_t pointer : kPointerSizes) {
    EventBuilder built(pointer);
    built.Pointer(L"UniqueProcessKey", kProcessKey)
        .U32(L"ProcessId", kChildPid)
        .U32(L"ParentId", kParentPid)
        .U32(L"SessionId", 1)
        .U32(L"ExitStatus", kStillActive)
        .Pointer(L"DirectoryTableBase", 2)
        .U32(L"Flags", 3)
        .Pointer(L"TokenUser", 4)
        .Pointer(L"TokenAttributes", 0)
        .Raw(kSid)
        .Ansi(L"ImageFileName", kImage)
        .Utf16(L"CommandLine", u"mock.exe --flagword")
        .Utf16(L"PackageFullName", u"")
        .Utf16(L"ApplicationId", u"");
    for (const std::uint8_t opcode :
         {etw::process_op::kStart, etw::process_op::kEnd, etw::process_op::kRundownStart}) {
      const Draft draft = Decoded(built, kProcess, opcode);
      EXPECT_EQ(draft.record.pid, kChildPid);
      EXPECT_EQ(draft.record.info2, kParentPid);
      EXPECT_EQ(draft.record.key, kProcessKey);
      EXPECT_EQ(draft.record.value, kStillActive);
      EXPECT_EQ(draft.parts.at(PartIndex(Part::kName)).size(), kImage.size());
      EXPECT_EQ(PartText(draft, Part::kDetail), L"mock.exe --flagword");
    }
  }
}

}  // namespace
}  // namespace qi::capture
