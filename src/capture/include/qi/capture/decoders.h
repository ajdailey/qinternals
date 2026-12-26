#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {

// Microsoft-Windows-Kernel-File {EDD08927-9CC4-4E65-B970-C2560FB5C289}.
inline constexpr native::Guid kKernelFileProvider{
    .data1 = 0xEDD08927,
    .data2 = 0x9CC4,
    .data3 = 0x4E65,
    .data4 = {0xB9, 0x70, 0xC2, 0x56, 0x0F, 0xB5, 0xC2, 0x89}};
// Microsoft-Windows-Kernel-Registry {70EB4F03-C1DE-4F73-A051-33D13D5413BD}.
inline constexpr native::Guid kKernelRegistryProvider{
    .data1 = 0x70EB4F03,
    .data2 = 0xC1DE,
    .data3 = 0x4F73,
    .data4 = {0xA0, 0x51, 0x33, 0xD1, 0x3D, 0x54, 0x13, 0xBD}};
// Microsoft-Windows-Kernel-Process {22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}.
inline constexpr native::Guid kKernelProcessProvider{
    .data1 = 0x22FB2CD6,
    .data2 = 0x0E7B,
    .data3 = 0x422B,
    .data4 = {0xA0, 0xC7, 0x2F, 0xAD, 0x1F, 0xD0, 0xE7, 0x16}};

// Microsoft-Windows-Kernel-EventTracing {B675EC37-BDB6-4648-BC92-F3FDC74D3CA2}: writes the user
// part of a stack Windows captured in two parts into the same session, unasked.
inline constexpr native::Guid kKernelEventTracingProvider{
    .data1 = 0xB675EC37,
    .data2 = 0xBDB6,
    .data3 = 0x4648,
    .data4 = {0xBC, 0x92, 0xF3, 0xFD, 0xC7, 0x4D, 0x3C, 0xA2}};

// The IRP major functions of a kFilterOperation record's `info`.
namespace irp_major {
inline constexpr std::uint32_t kQueryVolumeInformation = 0x0A;
inline constexpr std::uint32_t kSetVolumeInformation = 0x0B;
inline constexpr std::uint32_t kDeviceControl = 0x0E;
inline constexpr std::uint32_t kInternalDeviceControl = 0x0F;
}  // namespace irp_major

// Decodes the events of one source into drafts: the event's fields by name through its TDH layout
// (etw::PayloadReader, every read bounds-checked), never by a fixed offset, except where a source
// documents one. Called on the consumer thread during the event's callback; the draft's parts view
// the event.
class Decoder {
 public:
  Decoder() = default;
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;
  Decoder(Decoder&&) = delete;
  Decoder& operator=(Decoder&&) = delete;
  virtual ~Decoder() = default;

  // Whether the decoder reads `provider`'s events.
  [[nodiscard]] virtual bool Reads(const native::Guid& provider) const = 0;
  // nullopt for an event of the source that no later stage needs; an error for one whose
  // layout cannot be found or does not carry a field the operation needs, or whose payload is
  // cut short. Looks the layout up in `schemas` only for an event it decodes.
  [[nodiscard]] virtual Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                            etw::SchemaCache& schemas) const = 0;
};

// The ids of the Kernel-File and the Kernel-Registry events that make a row, for the stacks of no
// other event (EtwProvider::stack_events).
[[nodiscard]] std::vector<std::uint16_t> FileStackEvents();
[[nodiscard]] std::vector<std::uint16_t> RegistryStackEvents();

// The manifest session's decoders: Kernel-File, -Registry, -Process, -Network and the user stacks
// of -EventTracing.
[[nodiscard]] std::vector<std::unique_ptr<Decoder>> ManifestDecoders();
// The system-logger session's decoder: the FileIo, Registry and Process event classes.
[[nodiscard]] std::vector<std::unique_ptr<Decoder>> KernelDecoders();

}  // namespace qi::capture
