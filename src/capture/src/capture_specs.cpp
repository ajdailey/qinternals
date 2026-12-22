#include "qi/capture/capture_specs.h"

#include <cstdint>
#include <string>

#include "qi/capture/decoders.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {

etw::SessionSpec ManifestSessionSpec(const CaptureOptions& options) {
  const auto provider = [](const native::Guid& id, std::uint64_t keywords, bool stacks,
                           std::uint64_t rundown) {
    return native::EtwProvider{.id = id,
                               .level = etw::kTraceLevelVerbose,
                               .keywords = keywords,
                               .stacks = stacks,
                               .rundown_keywords = rundown};
  };
  return {.kind = std::wstring(kManifestSessionKind),
          .mode = native::EtwLoggerMode::kRealTime,
          .providers = {provider(kKernelProcessProvider, kProcessKeywords, false, 0),
                        provider(kKernelFileProvider, kFileKeywords, true, kFileNameKeyword),
                        provider(kKernelRegistryProvider, kAllKeywords, true, 0),
                        provider(etw::kKernelNetworkProvider, kAllKeywords, false, 0)},
          .classic_flags = 0,
          .buffer_kib = options.buffer_kib,
          .minimum_buffers = options.minimum_buffers,
          .maximum_buffers = options.maximum_buffers,
          .flush_timer = options.flush_timer,
          .stacks = options.stacks};
}

etw::SessionSpec KernelSessionSpec(const CaptureOptions& options) {
  return {.kind = std::wstring(kKernelSessionKind),
          .mode = native::EtwLoggerMode::kSystemLogger,
          .providers = {},
          .classic_flags = kKernelFlags,
          .buffer_kib = options.buffer_kib,
          .minimum_buffers = options.minimum_buffers,
          .maximum_buffers = options.maximum_buffers,
          .flush_timer = options.flush_timer,
          .stacks = false};
}

}  // namespace qi::capture
