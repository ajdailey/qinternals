// The system-logger session's decoder. Classic events share id 0; the opcode tells them apart,
// and the schema cache keys their layouts by it.

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "decode_support.h"
#include "payload_fields.h"
#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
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

[[nodiscard]] EventName What(std::wstring_view event_class, const native::EtwEvent& event) {
  return {.source = event_class,
          .number_kind = L"opcode",
          .number = static_cast<unsigned>(event.opcode),
          .version = static_cast<unsigned>(event.version)};
}

[[nodiscard]] bool IsName(std::uint8_t opcode) {
  return opcode == etw::file_io::kName || opcode == etw::file_io::kFileCreate ||
         opcode == etw::file_io::kFileDelete || opcode == etw::file_io::kFileRundown;
}

[[nodiscard]] bool IsMap(std::uint8_t opcode) {
  return opcode >= etw::file_io::kMapFile && opcode <= etw::file_io::kMapFileRundownEnd;
}

// The major functions the costly option shows; a filter's callback for any other is not kept.
[[nodiscard]] bool IsShownMajor(std::uint64_t major) {
  return major == irp_major::kQueryVolumeInformation || major == irp_major::kSetVolumeInformation ||
         major == irp_major::kDeviceControl || major == irp_major::kInternalDeviceControl;
}

// A filter's callback before an operation; no Status, which only the completion events have.
[[nodiscard]] Result<std::optional<Draft>> DecodeFilterOperation(const native::EtwEvent& event,
                                                                 etw::SchemaCache& schemas) {
  Result<std::optional<Draft>> decoded =
      WithLayout(event, schemas, What(L"FileIo", event),
                 StartDraft(event, Source::kKernelFile, Operation::kFilterOperation),
                 [](FieldCollector& read, Draft& draft) {
                   RawRecord& record = draft.record;
                   record.info = static_cast<std::uint32_t>(read.Unsigned(L"MajorFunction"));
                   if (!IsShownMajor(record.info)) {
                     return;
                   }
                   record.irp = read.Optional(L"IrpPtr");
                   record.object = read.Unsigned(L"FileObject");
                   record.key = read.Optional(L"FileContext");
                   record.value = read.Unsigned(L"RoutineAddr");
                 });
  if (decoded && *decoded && !IsShownMajor((*decoded)->record.info)) {
    return std::nullopt;
  }
  return decoded;
}

// FileIo: names, view maps, create initiations and the other initiations, which tie a file
// object to its file key. Map events have no schema (Observed, 26300) and decode by
// etw::ReadMapFile; a name event whose schema is missing decodes by etw::ReadFileName.
[[nodiscard]] Result<std::optional<Draft>> DecodeFileIo(const native::EtwEvent& event,
                                                        etw::SchemaCache& schemas) {
  const EventName what = What(L"FileIo", event);
  const std::uint8_t opcode = event.opcode;
  if (IsMap(opcode)) {
    const Result<etw::MapFileFields> map = etw::ReadMapFile(event.payload, event.pointer_size);
    if (!map) {
      return std::unexpected(map.error());
    }
    const Operation operation = opcode == etw::file_io::kMapFile     ? Operation::kMapFile
                                : opcode == etw::file_io::kUnmapFile ? Operation::kUnmapFile
                                                                     : Operation::kMapFileRundown;
    Draft draft = StartDraft(event, Source::kKernelFile, operation);
    RawRecord& record = draft.record;
    if (map->pid != 0) {
      record.pid = map->pid;
    }
    record.object = map->view_base;
    record.key = map->file_key;
    record.value = map->view_size;
    record.value2 = map->byte_offset;
    record.irp = map->misc;
    record.info = opcode;
    return draft;
  }
  if (IsName(opcode)) {
    const Operation operation = opcode == etw::file_io::kFileDelete
                                    ? Operation::kKernelFileNameDelete
                                    : Operation::kKernelFileName;
    if (!schemas.Find(event)) {
      const Result<etw::FileNameFields> name = etw::ReadFileName(event.payload, event.pointer_size);
      if (!name) {
        return std::unexpected(name.error());
      }
      Draft draft = StartDraft(event, Source::kKernelFile, operation);
      draft.record.object = name->file_object;
      SetPart(draft, Part::kName, name->name);
      return draft;
    }
    return WithLayout(event, schemas, what, StartDraft(event, Source::kKernelFile, operation),
                      [](FieldCollector& read, Draft& draft) {
                        draft.record.object = read.Unsigned(L"FileObject");
                        SetPart(draft, Part::kName, read.Text(L"FileName"));
                      });
  }
  if (opcode == etw::file_io::kCreate) {
    return WithLayout(event, schemas, what,
                      StartDraft(event, Source::kKernelFile, Operation::kKernelFileCreate),
                      [](FieldCollector& read, Draft& draft) {
                        RawRecord& record = draft.record;
                        record.irp = read.Optional(L"IrpPtr");
                        record.object = read.Unsigned(L"FileObject");
                        if (const std::uint64_t thread = read.Optional(L"TTID"); thread != 0) {
                          record.tid = static_cast<std::uint32_t>(thread);
                        }
                        record.info = static_cast<std::uint32_t>(read.Optional(L"CreateOptions"));
                        record.info2 = static_cast<std::uint32_t>(read.Optional(L"FileAttributes"));
                        record.value2 = read.Optional(L"ShareAccess");
                        SetPart(draft, Part::kName, read.Text(L"OpenPath"));
                      });
  }
  if (opcode >= etw::file_io::kFirstOperation && opcode <= etw::file_io::kLastOperation) {
    return WithLayout(event, schemas, what,
                      StartDraft(event, Source::kKernelFile, Operation::kKernelFileOperation),
                      [opcode](FieldCollector& read, Draft& draft) {
                        RawRecord& record = draft.record;
                        record.irp = read.Optional(L"IrpPtr");
                        record.object = read.Unsigned(L"FileObject");
                        record.key = read.Unsigned(L"FileKey");
                        if (const std::uint64_t thread = read.Optional(L"TTID"); thread != 0) {
                          record.tid = static_cast<std::uint32_t>(thread);
                        }
                        record.info = opcode;
                      });
  }
  if (opcode == etw::file_io::kFilterPreOperation) {
    return DecodeFilterOperation(event, schemas);
  }
  return std::nullopt;
}

// Registry: key control block names (create and rundown) and their deletes, and the operations on a
// key. Kernel-Registry gives the address of the key object and not of its control block, so the
// merge pairs the two events of an operation (KeyBlocks).
[[nodiscard]] Result<std::optional<Draft>> DecodeRegistry(const native::EtwEvent& event,
                                                          etw::SchemaCache& schemas) {
  const std::uint8_t opcode = event.opcode;
  Operation operation = Operation::kKcbName;
  switch (opcode) {
    case etw::registry_op::kKcbCreate:
    case etw::registry_op::kKcbRundownBegin:
    case etw::registry_op::kKcbRundownEnd:
      break;
    case etw::registry_op::kKcbDelete:
      operation = Operation::kKcbNameDelete;
      break;
    default:
      if (!etw::registry_op::IsKeyOperation(opcode)) {
        return std::nullopt;
      }
      operation = Operation::kKcbOperation;
      break;
  }
  return WithLayout(event, schemas, What(L"Registry", event),
                    StartDraft(event, Source::kKernelRegistry, operation),
                    [opcode, operation](FieldCollector& read, Draft& draft) {
                      draft.record.object = read.Unsigned(L"KeyHandle");
                      if (operation == Operation::kKcbOperation) {
                        draft.record.info = opcode;
                        return;
                      }
                      if (const std::optional<std::uint64_t> status = read.IfPresent(L"Status")) {
                        SetStatus(draft, *status);
                      }
                      SetPart(draft, Part::kName, read.Text(L"KeyName"));
                    });
}

// Process: start (the command line, cut at 512 characters on build 20348 and at 1024 on 26100 and
// 26300), its rundown, and end. The image name is ANSI.
[[nodiscard]] Result<std::optional<Draft>> DecodeProcess(const native::EtwEvent& event,
                                                         etw::SchemaCache& schemas) {
  Operation operation = Operation::kNone;
  switch (event.opcode) {
    case etw::process_op::kStart:
      operation = Operation::kKernelProcessStart;
      break;
    case etw::process_op::kRundownStart:
      operation = Operation::kKernelProcessRundown;
      break;
    case etw::process_op::kEnd:
      operation = Operation::kKernelProcessEnd;
      break;
    default:
      return std::nullopt;
  }
  Draft draft = StartDraft(event, Source::kKernelProcess, operation);
  draft.record.flags = static_cast<std::uint8_t>(draft.record.flags | record_flag::kAnsiName);
  return WithLayout(event, schemas, What(L"Process", event), draft,
                    [](FieldCollector& read, Draft& filled) {
                      RawRecord& record = filled.record;
                      record.pid = static_cast<std::uint32_t>(read.Unsigned(L"ProcessId"));
                      record.info2 = static_cast<std::uint32_t>(read.Optional(L"ParentId"));
                      record.key = read.Optional(L"UniqueProcessKey");
                      record.value = read.Optional(L"ExitStatus");
                      SetPart(filled, Part::kName, read.Text(L"ImageFileName"));
                      SetPart(filled, Part::kDetail, read.OptionalText(L"CommandLine"));
                    });
}

// Image: the start rundown, which lists what each process and the kernel had loaded, and the loads
// and unloads after it, which Kernel-Process reports from its own start only. Decoded by
// etw::ReadImage, as the map-file rundown is.
[[nodiscard]] Result<std::optional<Draft>> DecodeImage(const native::EtwEvent& event) {
  Operation operation = Operation::kNone;
  switch (event.opcode) {
    case etw::image_op::kRundownStart:
      operation = Operation::kKernelImageRundown;
      break;
    case etw::image_op::kLoad:
      operation = Operation::kKernelImageLoad;
      break;
    case etw::image_op::kUnload:
      operation = Operation::kKernelImageUnload;
      break;
    default:
      return std::nullopt;
  }
  const Result<etw::ImageFields> image = etw::ReadImage(event.payload, event.pointer_size);
  if (!image) {
    return std::unexpected(image.error());
  }
  Draft draft = StartDraft(event, Source::kKernelImage, operation);
  draft.record.pid = image->pid;
  draft.record.key = image->base;
  draft.record.value = image->size;
  SetPart(draft, Part::kName, image->name);
  return draft;
}

class KernelDecoder final : public Decoder {
 public:
  [[nodiscard]] bool Reads(const native::Guid& provider) const override {
    return provider == etw::kFileIoClass || provider == etw::kRegistryClass ||
           provider == etw::kProcessClass || provider == etw::kImageClass;
  }

  [[nodiscard]] Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                    etw::SchemaCache& schemas) const override {
    if (event.provider == etw::kFileIoClass) {
      return DecodeFileIo(event, schemas);
    }
    if (event.provider == etw::kRegistryClass) {
      return DecodeRegistry(event, schemas);
    }
    if (event.provider == etw::kProcessClass) {
      return DecodeProcess(event, schemas);
    }
    if (event.provider == etw::kImageClass) {
      return DecodeImage(event);
    }
    return std::nullopt;
  }
};

}  // namespace

std::vector<std::unique_ptr<Decoder>> KernelDecoders() {
  std::vector<std::unique_ptr<Decoder>> decoders;
  decoders.push_back(std::make_unique<KernelDecoder>());
  return decoders;
}

}  // namespace qi::capture
